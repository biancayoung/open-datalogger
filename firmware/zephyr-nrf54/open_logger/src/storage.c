/* SPDX-License-Identifier: Apache-2.0 */
#include "ol_control.h"
#include "ol_services.h"
#include "ol_integrated.h"
#include "ol_time.h"
#include "fingers.h"

#include <ff.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>
#include <zephyr/storage/disk_access.h>
#include <zephyr/sys/atomic.h>
#include <stdio.h>

LOG_MODULE_REGISTER(ol_storage, LOG_LEVEL_INF);

#define SD_NODE DT_NODELABEL(open_datalogger)
#define SD_PATH "/SD:"
#define DATA_PATH "/SD:/DATA/ENV.CSV"
#define MAX_FILES 32
#define MAX_FILE_CHUNK 504
#define FILE_READ_IDLE_MS 8000u
#define MAX_PATH_LENGTH (MAX_FILE_NAME + sizeof(CONFIG_OL_SYNC_DIR) + 16)
#define FILE_DIR(mirror) ((mirror) ? "/SD:/" CONFIG_OL_SYNC_DIR "/DATA" : "/SD:/DATA")
#define SD_RETRY_MAX_MS 3000u
/* ENV.CSV rotates to ENV_<n>.CSV once it reaches this size. */
#define MAX_LOG_BYTES (512u * 1024u)

static const struct gpio_dt_spec sd_power = GPIO_DT_SPEC_GET(SD_NODE, sd_power_gpios);
static const struct gpio_dt_spec sd_detect = GPIO_DT_SPEC_GET(SD_NODE, sd_detect_gpios);
static FATFS fat_fs;
static struct fs_mount_t mount = {
	.type = FS_FATFS,
	.fs_data = &fat_fs,
	.flags = FS_MOUNT_FLAG_NO_FORMAT,
	.mnt_point = SD_PATH,
};
static K_MUTEX_DEFINE(storage_mutex);
static bool power_ready;
static bool mounted;
static atomic_t sync_owner;
/* Protected by storage_mutex. Zero next_offset means no active download. */
static struct {
	char name[MAX_FILE_NAME + 1];
	uint32_t size;
	uint32_t next_offset;
	uint32_t expires_at;
	bool mirror;
} file_read;
static atomic_t power_enabled;
static atomic_t user_power_off;
static bool card_initialized;
/*
 * Physical SD_DET levels. The socket polarity is not verified and Zephyr's
 * SPI SDHC driver treats a high detect pin as "card present", so the driver
 * gets no cd-gpios and this module only reacts to level changes.
 */
static int card_present_level = -1;
static int last_init_level = -1;
static uint32_t retry_at;
static uint32_t retry_delay_ms = 1000;
static int last_init_error;
static uint32_t cached_total_kib;
static uint32_t cached_free_kib;
static uint32_t usage_refresh_at;

/*
 * OLP_GET_STORAGE must never wait for SD initialization or touch the card.
 * Publish a snapshot while the storage mutex is held, then let the serial
 * command worker copy it without acquiring that mutex.
 */
struct storage_visible_state {
	bool mounted;
	int last_error;
	uint32_t total_kib;
	uint32_t free_kib;
};
static struct storage_visible_state visible_state;
static struct k_spinlock visible_lock;

static void storage_publish_status_locked(void)
{
	k_spinlock_key_t key = k_spin_lock(&visible_lock);

	if (!mounted) {
		file_read.next_offset = 0;
	}
	visible_state.mounted = mounted;
	visible_state.last_error = last_init_error;
	visible_state.total_kib = cached_total_kib;
	visible_state.free_kib = cached_free_kib;
	k_spin_unlock(&visible_lock, key);
}

static int storage_refresh_usage_locked(void)
{
	struct fs_statvfs stats;
	int ret = fs_statvfs(SD_PATH, &stats);

	if (ret) {
		return ret;
	}
	cached_total_kib = MIN((uint64_t)stats.f_blocks * stats.f_frsize / 1024,
			       UINT32_MAX);
	cached_free_kib = MIN((uint64_t)stats.f_bfree * stats.f_frsize / 1024,
			      UINT32_MAX);
	return 0;
}

static void storage_recover_outbox_locked(void)
{
	struct fs_dir_t dir;
	struct fs_dirent entry;
	char path[MAX_PATH_LENGTH];
	unsigned int cleaned = 0;

	fs_dir_t_init(&dir);
	if (fs_opendir(&dir, SD_PATH "/DATA") != 0) {
		return;
	}
	while (fs_readdir(&dir, &entry) == 0 && entry.name[0]) {
		size_t len = strlen(entry.name);

		if (entry.type != FS_DIR_ENTRY_FILE || len < 5) {
			continue;
		}
		if (strcmp(entry.name + len - 4, ".TMP") == 0 ||
		    strcmp(entry.name + len - 4, ".tmp") == 0) {
			if (snprintk(path, sizeof(path), SD_PATH "/DATA/%s", entry.name) < sizeof(path)) {
				if (fs_unlink(path) == 0) {
					cleaned++;
				}
			}
		}
	}
	fs_closedir(&dir);
	if (cleaned > 0) {
		LOG_WRN("Outbox recovery: removed %u incomplete .TMP artifact(s) from DATA/", cleaned);
	}
}

static void storage_bump_boot_id_locked(void)
{
	static bool boot_id_loaded;
	struct fs_file_t file;
	char buf[16];
	uint32_t id = 0;

	if (boot_id_loaded) {
		return;
	}
	fs_file_t_init(&file);
	if (fs_open(&file, SD_PATH "/BOOT_ID.TXT", FS_O_READ) == 0) {
		ssize_t n = fs_read(&file, buf, sizeof(buf) - 1);

		(void)fs_close(&file);
		if (n > 0) {
			buf[n] = '\0';
			for (ssize_t i = 0; i < n && buf[i] >= '0' && buf[i] <= '9'; ++i) {
				id = id * 10u + (uint32_t)(buf[i] - '0');
			}
		}
	}
	id++;
	int len = snprintk(buf, sizeof(buf), "%u\n", id);

	if (len > 0 && len < (int)sizeof(buf)) {
		fs_file_t_init(&file);
		if (fs_open(&file, SD_PATH "/BOOT_ID.TMP", FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC) == 0) {
			ssize_t w = fs_write(&file, buf, (size_t)len);
			int s = (w == len) ? fs_sync(&file) : -EIO;
			int c = fs_close(&file);

			if (!s && !c) {
				(void)fs_rename(SD_PATH "/BOOT_ID.TMP", SD_PATH "/BOOT_ID.TXT");
			} else {
				(void)fs_unlink(SD_PATH "/BOOT_ID.TMP");
			}
		}
	}
	ol_time_init_boot_id(id);
	boot_id_loaded = true;
}

int ol_storage_init(void)
{
	int ret;

	if (atomic_get(&user_power_off)) {
		return -EBUSY;
	}
	if (!gpio_is_ready_dt(&sd_power) || !gpio_is_ready_dt(&sd_detect)) {
		return -ENODEV;
	}
	k_mutex_lock(&storage_mutex, K_FOREVER);
	if (atomic_get(&user_power_off) || !ol_control_carrier_power_ready()) {
		k_mutex_unlock(&storage_mutex);
		return -EBUSY;
	}
	ret = gpio_pin_configure_dt(&sd_power, GPIO_OUTPUT_INACTIVE);
	if (ret) {
		k_mutex_unlock(&storage_mutex);
		return ret;
	}
	power_ready = true;
	mounted = false;
	card_present_level = -1;
	if (!card_initialized) {
		ret = gpio_pin_configure_dt(&sd_detect, GPIO_INPUT);
		if (ret) {
			goto out;
		}
		card_initialized = true;
	}
	last_init_level = gpio_pin_get_dt(&sd_detect);
	ret = disk_access_ioctl("SD", DISK_IOCTL_CTRL_INIT, NULL);
	if (!ret) {
		ret = fs_mount(&mount);
	}
	if (!ret) {
		/* Trust the detect level only after the card has actually answered. */
		card_present_level = gpio_pin_get_dt(&sd_detect);
		if (card_present_level < 0) {
			(void)fs_unmount(&mount);
			ret = card_present_level;
		}
	}
	if (!ret) {
		mounted = true;
		retry_at = 0;
		retry_delay_ms = 1000;
		last_init_error = 0;
		storage_bump_boot_id_locked();
		storage_recover_outbox_locked();
		if (storage_refresh_usage_locked()) {
			LOG_WRN("SD mounted but capacity query failed");
		}
		LOG_INF("SD mounted at %s (detect level %d)", SD_PATH, card_present_level);
	} else {
		card_present_level = -1;
		retry_at = k_uptime_get_32() + retry_delay_ms;
		/* Keep retrying promptly so a card inserted after power-on mounts without reset. */
		retry_delay_ms = MIN(retry_delay_ms * 2, SD_RETRY_MAX_MS);
		disk_access_ioctl("SD", DISK_IOCTL_CTRL_DEINIT, NULL);
		(void)gpio_pin_set_dt(&sd_power, 0);
		LOG_WRN("SD unavailable (%d); insert a FAT-formatted card", ret);
	}
out:
	last_init_error = ret;
	if (!ret) {
		atomic_set(&power_enabled, 1);
	}
	storage_publish_status_locked();
	k_mutex_unlock(&storage_mutex);
	return ret;
}

bool ol_storage_mounted(void)
{
	k_spinlock_key_t key = k_spin_lock(&visible_lock);
	bool mounted_value = visible_state.mounted;

	k_spin_unlock(&visible_lock, key);
	return mounted_value;
}

bool ol_storage_power_enabled(void)
{
	return atomic_get(&power_enabled) != 0;
}

int ol_storage_set_power(bool enabled)
{
	int ret = 0;

	if (!gpio_is_ready_dt(&sd_power)) {
		return -ENODEV;
	}
	if (enabled) {
		if (k_mutex_lock(&storage_mutex, K_MSEC(500))) {
			return -EBUSY;
		}
		if (!ol_control_carrier_power_ready()) {
			k_mutex_unlock(&storage_mutex);
			return -EACCES;
		}
		atomic_set(&user_power_off, 0);
		if (!atomic_get(&power_enabled)) {
			/*
			 * Keep SD_EN owned by the SDHC driver. The next storage poll
			 * performs its normal OFF -> INIT -> mount power sequence.
			 */
			atomic_set(&power_enabled, 1);
			mounted = false;
			card_present_level = -1;
			retry_at = 0;
			retry_delay_ms = 1000;
			last_init_error = 0;
			cached_total_kib = 0;
			cached_free_kib = 0;
			storage_publish_status_locked();
		} else {
			retry_at = 0;
			retry_delay_ms = 1000;
			last_init_error = 0;
		}
		k_mutex_unlock(&storage_mutex);
		return ret;
	}

	/* Stop poll/append retries before waiting for the SD owner to release its lock. */
	atomic_set(&user_power_off, 1);
	if (k_mutex_lock(&storage_mutex, K_MSEC(500))) {
		atomic_set(&user_power_off, 0);
		return -EBUSY;
	}
	if (mounted) {
		ret = fs_unmount(&mount);
		if (ret) {
			goto failed;
		}
	}
	(void)disk_access_ioctl("SD", DISK_IOCTL_CTRL_DEINIT, NULL);
	ret = gpio_pin_set_dt(&sd_power, 0);
	if (ret) {
		goto failed;
	}
	mounted = false;
	card_present_level = -1;
	cached_total_kib = 0;
	cached_free_kib = 0;
	last_init_error = 0;
	atomic_set(&power_enabled, 0);
	storage_publish_status_locked();
	k_mutex_unlock(&storage_mutex);
	return 0;

failed:
	/* Keep the card usable if the filesystem could not be left cleanly. */
	atomic_set(&user_power_off, 0);
	k_mutex_unlock(&storage_mutex);
	return ret;
}

static bool card_removed(void)
{
	int level;

	if (!mounted || card_present_level < 0) {
		return false;
	}
	level = gpio_pin_get_dt(&sd_detect);
	if (level < 0 || level == card_present_level) {
		return false;
	}
	/* Contact bounce while the card is being pulled out. */
	k_msleep(20);
	level = gpio_pin_get_dt(&sd_detect);
	return level >= 0 && level != card_present_level;
}

int ol_storage_poll(void)
{
	int level;

	if (atomic_get(&sync_owner)) {
		return -EBUSY;
	}

	if (atomic_get(&user_power_off)) {
		return -ENODEV;
	}
	if (!power_ready || !card_initialized) {
		if (retry_at && (int32_t)(k_uptime_get_32() - retry_at) < 0) {
			return -EBUSY;
		}
		return ol_storage_init();
	}
	if (card_removed()) {
		int ret;

		k_mutex_lock(&storage_mutex, K_FOREVER);
		LOG_WRN("SD card removed");
		ret = fs_unmount(&mount);
		if (!ret) {
			ret = disk_access_ioctl("SD", DISK_IOCTL_CTRL_DEINIT, NULL);
		}
		if (ret) {
			LOG_ERR("SD removal cleanup failed: %d; media may still be active", ret);
		}
		mounted = false;
		card_present_level = -1;
		retry_at = 0;
		retry_delay_ms = 1000;
		last_init_error = 0;
		last_init_level = gpio_pin_get_dt(&sd_detect);
		gpio_pin_set_dt(&sd_power, 0);
		cached_total_kib = 0;
		cached_free_kib = 0;
		storage_publish_status_locked();
		k_mutex_unlock(&storage_mutex);
		return -ENODEV;
	}
	if (!mounted) {
		level = gpio_pin_get_dt(&sd_detect);
		if (level >= 0 && level != last_init_level) {
			/* The detect level changed since the last attempt: retry at once. */
			retry_at = 0;
			retry_delay_ms = 1000;
		} else if (retry_at && (int32_t)(k_uptime_get_32() - retry_at) < 0) {
			return -EBUSY;
		}
		return ol_storage_init();
	}
	if (mounted &&
	    (int32_t)(k_uptime_get_32() - usage_refresh_at) >= 0) {
		if (k_mutex_lock(&storage_mutex, K_NO_WAIT)) {
			return -EBUSY;
		}
		if (mounted) {
			(void)storage_refresh_usage_locked();
			storage_publish_status_locked();
		}
		k_mutex_unlock(&storage_mutex);
		usage_refresh_at = k_uptime_get_32() + 10000;
	}
	return mounted ? 0 : -ENODEV;
}

int ol_storage_status(uint8_t *out, size_t capacity)
{
	struct storage_visible_state state;
	k_spinlock_key_t key;

	if (capacity < 13) {
		return -ENOSPC;
	}
	key = k_spin_lock(&visible_lock);
	state = visible_state;
	k_spin_unlock(&visible_lock, key);
	out[0] = state.mounted;
	out[1] = 0;
	out[2] = state.last_error < 0 ? (uint8_t)MIN(-state.last_error, UINT8_MAX) : 0;
	olp_put_le32(out + 3, state.total_kib);
	olp_put_le32(out + 7, state.free_kib);
	out[11] = 0;
	out[12] = 0;
	return 13;
}

/* Append one CSV cell: empty when invalid (never a fabricated zero), then the
 * column separator. Returns the new offset, clamped to capacity.
 */
static size_t csv_put(char *line, size_t size, size_t off, bool valid,
		      const char *fmt, int32_t value)
{
	if (valid) {
		int written = snprintk(line + off, size - off, fmt, value);

		if (written > 0) {
			written = MIN(written, (int)(size - off) - 2);
			if (written > 0) {
				off += written;
			}
		}
	}
	if (off < size - 1) {
		line[off++] = ',';
	}
	return off;
}

static int rotate_log(const char *path, const char *stem)
{
	struct fs_dirent existing;
	char destination[MAX_PATH_LENGTH];

	for (unsigned int index = 1; index <= 999; ++index) {
		int length = snprintk(destination, sizeof(destination),
				      "/SD:/DATA/%s_%u.CSV", stem, index);

		if (length < 0 || length >= sizeof(destination)) {
			return -ENOSPC;
		}
		if (fs_stat(destination, &existing) == -ENOENT) {
			return fs_rename(path, destination);
		}
	}
	return -ENOSPC;
}

static int append_csv(const char *path, const char *stem, const char *header,
		      const char *line, size_t off)
{
	struct fs_file_t file;
	struct fs_dirent info;
	bool new_file;
	int ret;

	memset(&info, 0, sizeof(info));
	ret = fs_stat(path, &info);
	if (ret && ret != -ENOENT) {
		goto out;
	}
	new_file = (ret == -ENOENT || info.size == 0);
	/* Appends preserve the download prefix. Do not rotate during a USB read. */
	if (!new_file && info.size + (off_t)off > MAX_LOG_BYTES &&
	    (!file_read.next_offset ||
	     (int32_t)(k_uptime_get_32() - file_read.expires_at) >= 0)) {
		ret = rotate_log(path, stem);
		if (ret) {
			goto out;
		}
		new_file = true;
	}
	fs_file_t_init(&file);
	ret = fs_open(&file, path, FS_O_CREATE | FS_O_WRITE | FS_O_APPEND);
	if (ret) {
		goto out;
	}
	if (new_file) {
		ret = fs_write(&file, header, strlen(header));
		if (ret != (ssize_t)(strlen(header))) {
			ret = ret < 0 ? ret : -EIO;
			fs_close(&file);
			goto out;
		}
	}
	ret = fs_write(&file, line, off);
	if (ret != (ssize_t)off) {
		ret = ret < 0 ? ret : -EIO;
		fs_close(&file);
		goto out;
	}
	ret = fs_sync(&file);
	{
		int close_ret = fs_close(&file);
		if (!ret) {
			ret = close_ret;
		}
	}
out:
	return ret;
}

int ol_storage_append(const struct ol_log_record *record)
{
	static const char header[] =
		"format,uptime_ms,sequence,available,temp_cC,rh_cPct,"
		"battery_mV,battery_pct,charge_state,"
		"accel_mg_x,accel_mg_y,accel_mg_z,"
		"gyro_mdps_x,gyro_mdps_y,gyro_mdps_z,"
		"mic_rms,mic_peak,log_valid,err_env,err_imu,err_mic\n";
	char line[320];
	size_t off;
	size_t size = sizeof(line);
	int ret;

	if (k_mutex_lock(&storage_mutex, K_MSEC(50))) {
		return -EBUSY;
	}
	if (!mounted) {
		ret = -EIO;
		goto out;
	}
	/* Policy: no valid sensor state at all -> no row (no fake health noise). */
	if (record->log_valid == 0 && !(record->sample.available & OL_SENSOR_VISION)) {
		ret = 0;
		goto out;
	}
	off = snprintk(line, size, "v2,%lld,%u,%u,",
		       record->sample.uptime_ms, record->sample.sequence,
		       record->sample.available);
	off = csv_put(line, size, off, record->log_valid & OL_LOG_ENV, "%d",
		      record->sample.temperature_centi_c);
	off = csv_put(line, size, off, record->log_valid & OL_LOG_ENV, "%u",
		      (int32_t)record->sample.humidity_centi_percent);
	off = csv_put(line, size, off, record->log_valid & OL_LOG_BATTERY_MV, "%u",
		      record->sample.battery_mv);
	off = csv_put(line, size, off, record->sample.battery_percent != 0xff, "%u",
		      record->sample.battery_percent);
	off = csv_put(line, size, off, record->log_valid & OL_LOG_CHARGE, "%u",
		      record->charge_state);
	for (int i = 0; i < 3; ++i) {
		off = csv_put(line, size, off, record->log_valid & OL_LOG_IMU, "%d",
			      record->accel_mg[i]);
	}
	for (int i = 0; i < 3; ++i) {
		off = csv_put(line, size, off, record->log_valid & OL_LOG_IMU, "%d",
			      record->gyro_mdps[i]);
	}
	off = csv_put(line, size, off, record->log_valid & OL_LOG_MIC, "%u",
		      record->mic_rms);
	off = csv_put(line, size, off, record->log_valid & OL_LOG_MIC, "%u",
		      record->mic_peak);
	off = csv_put(line, size, off, true, "%u", record->log_valid);
	/* Error cells are status, always numeric: 0 = last read OK. */
	off = csv_put(line, size, off, true, "%u", record->env_error);
	off = csv_put(line, size, off, true, "%u", record->imu_error);
	off = csv_put(line, size, off, true, "%u", record->mic_error);
	/* Last cell: close the row instead of the separator. */
	if (off > 0) {
		line[off - 1] = '\n';
	}

	ret = fs_mkdir("/SD:/DATA");
	if (ret && ret != -EEXIST) {
		goto out;
	}
	ret = append_csv(DATA_PATH, "ENV", header, line, off);
	if (!ret && (record->sample.available & OL_SENSOR_VISION)) {
		const struct ol_vision_sample *v = &record->vision;
		const char *state = v->stable >= 0 ? "count" :
			v->stable == FINGER_NONE ? "none" : v->stable == FINGER_WAIT ? "wait" :
			v->stable == FINGER_MULTIPLE ? "multiple" :
			v->stable == FINGER_OTHER_MODEL ? "other" : "unknown";
		char stable[5] = {0}, raw[5] = {0};

		if (v->stable >= 0) {
			snprintk(stable, sizeof(stable), "%d", v->stable);
		}
		if (v->raw >= 0) {
			snprintk(raw, sizeof(raw), "%d", v->raw);
		}
		int n = snprintk(line, sizeof(line), "%lld,%u,%u,%s,%s,%s,%u,%u\n",
				 record->sample.uptime_ms, record->sample.sequence,
				 record->sample.vision_events, state, stable, raw, v->mask, v->score);
		ret = n <= 0 || (size_t)n >= sizeof(line) ? -ENOSPC :
			append_csv(SD_PATH "/DATA/VISION.CSV", "VISION",
				   "uptime_ms,sequence,frame,state,fingers,raw,mask,score\n",
				   line, n);
	}
out:
	k_mutex_unlock(&storage_mutex);
	return ret < 0 ? ret : 0;
}

static bool safe_filename(const char *name)
{
	if (!name[0] || name[0] == '.' || strchr(name, '/') || strchr(name, '\\') ||
	    strchr(name, ':')) {
		return false;
	}
	for (const char *p = name; *p; p++) {
		if ((uint8_t)*p < 0x20) {
			return false;
		}
	}
	return true;
}

int ol_storage_list_page(uint8_t *out, size_t capacity, bool mirror, uint16_t skip)
{
	struct fs_dir_t dir;
	struct fs_dirent entry;
	char path[MAX_PATH_LENGTH];
	size_t offset = 0;
	size_t count = 0;
	uint16_t skipped = 0;
	int ret = 0;

	if (capacity < 1) {
		return -ENOSPC;
	}
	/* An SD init attempt holds the lock for seconds: fail fast, don't stall OLP. */
	if (k_mutex_lock(&storage_mutex, K_MSEC(250))) {
		return -EBUSY;
	}
	if (!mounted) {
		ret = -ENOTSUP;
		goto out;
	}
	fs_dir_t_init(&dir);
	ret = fs_opendir(&dir, FILE_DIR(mirror));
	if (mirror && ret == -ENOENT) {
		ret = 0;
		goto out;
	}
	if (ret) {
		goto out;
	}
	while (!ret && count < MAX_FILES && offset < capacity) {
		ret = fs_readdir(&dir, &entry);
		if (ret || !entry.name[0]) {
			break;
		}
		if (entry.type != FS_DIR_ENTRY_FILE || !safe_filename(entry.name)) {
			continue;
		}
		if (skipped < skip) {
			skipped++;
			continue;
		}
		if (offset + strlen(entry.name) + 5 > capacity) {
			/* Caller can request the next page using skip += returned_count. */
			break;
		}
		if (snprintk(path, sizeof(path), "%s/%s", FILE_DIR(mirror), entry.name) >= sizeof(path)) {
			ret = -ENOSPC;
			break;
		}
		if (fs_stat(path, &entry)) {
			continue;
		}
		out[offset++] = strlen(entry.name);
		olp_put_le32(out + offset, MIN(entry.size, UINT32_MAX));
		offset += 4;
		memcpy(out + offset, entry.name, strlen(entry.name));
		offset += strlen(entry.name);
		count++;
		ret = 0;
	}
	fs_closedir(&dir);
out:
	k_mutex_unlock(&storage_mutex);
	if (ret) {
		return ret;
	}
	if (offset == 0 && capacity) {
		out[0] = 0;
		return 1;
	}
	return offset;
}

int ol_storage_list(uint8_t *out, size_t capacity, bool mirror)
{
	return ol_storage_list_page(out, capacity, mirror, 0u);
}

int ol_storage_read(const uint8_t *request, size_t request_length, bool mirror,
		    uint8_t *out, size_t capacity, size_t *out_length)
{
	uint32_t offset;
	uint32_t snapshot_size;
	uint16_t wanted;
	char name[MAX_FILE_NAME + 1];
	char path[MAX_PATH_LENGTH];
	struct fs_file_t file;
	struct fs_dirent info;
	ssize_t count = 0;
	size_t name_length;
	int ret;

	if (request_length < 7 || capacity < 8) {
		return -EINVAL;
	}
	name_length = request[6];
	if (name_length == 0 || name_length > MAX_FILE_NAME || request_length != 7 + name_length) {
		return -EINVAL;
	}
	memcpy(name, request + 7, name_length);
	name[name_length] = '\0';
	if (strlen(name) != name_length || !safe_filename(name)) {
		return -EINVAL;
	}
	offset = olp_get_le32(request);
	wanted = MIN((uint16_t)(request[4] | ((uint16_t)request[5] << 8)), capacity - 8);
	wanted = MIN(wanted, MAX_FILE_CHUNK);
	if (!wanted) {
		return -EINVAL;
	}
	if (k_mutex_lock(&storage_mutex, K_MSEC(250))) {
		return -EBUSY;
	}
	if (!mounted) {
		ret = -ENOTSUP;
		goto out;
	}
	if (offset && (file_read.mirror != mirror || offset != file_read.next_offset || strcmp(name, file_read.name) ||
		       (int32_t)(k_uptime_get_32() - file_read.expires_at) >= 0)) {
		k_mutex_unlock(&storage_mutex);
		return -ESTALE;
	}
	if (snprintk(path, sizeof(path), "%s/%s", FILE_DIR(mirror), name) >= sizeof(path)) {
		ret = -ENAMETOOLONG;
		goto out;
	}
	ret = fs_stat(path, &info);
	if (ret) {
		goto out;
	}
	if (info.type != FS_DIR_ENTRY_FILE || (uint64_t)info.size > UINT32_MAX) {
		ret = -EINVAL;
		goto out;
	}
	snapshot_size = offset ? file_read.size : (uint32_t)info.size;
	if (snapshot_size > info.size || offset > snapshot_size) {
		ret = -ESTALE;
		goto out;
	}
	wanted = MIN(wanted, snapshot_size - offset);
	fs_file_t_init(&file);
	ret = fs_open(&file, path, FS_O_READ);
	if (ret) {
		goto out;
	}
	ret = fs_seek(&file, offset, FS_SEEK_SET);
	if (!ret && wanted) {
		count = fs_read(&file, out + 8, wanted);
		ret = count < 0 ? count : (count == wanted ? 0 : -EIO);
	}
	int close_ret = fs_close(&file);

	if (!ret) {
		ret = close_ret;
	}
	if (!ret) {
		uint32_t next_offset = offset + count;

		olp_put_le32(out, next_offset);
		olp_put_le32(out + 4, snapshot_size);
		*out_length = count + 8;
		if (next_offset < snapshot_size) {
			memcpy(file_read.name, name, name_length + 1);
			file_read.mirror = mirror;
			file_read.size = snapshot_size;
			file_read.next_offset = next_offset;
			file_read.expires_at = k_uptime_get_32() + FILE_READ_IDLE_MS;
			goto unlock;
		}
	}
out:
	file_read.next_offset = 0;
unlock:
	k_mutex_unlock(&storage_mutex);
	return ret;
}

/* The transfer worker owns the mounted volume from manifest to final ACK.
 * Do not race a CSV append, an active USB read, an unmount or a photo save.
 */
int ol_storage_sync_begin(void)
{
	if (k_mutex_lock(&storage_mutex, K_MSEC(250))) {
		return -EBUSY;
	}
	int ret = 0;

	if (!mounted || atomic_get(&user_power_off)) {
		ret = -ENODEV;
	} else if (file_read.next_offset && (int32_t)(file_read.expires_at - k_uptime_get_32()) > 0) {
		ret = -EBUSY;
	}
	if (ret) {
		k_mutex_unlock(&storage_mutex);
	} else {
		atomic_set(&sync_owner, 1);
	}
	return ret;
}

void ol_storage_sync_end(void)
{
	usage_refresh_at = 0;
	atomic_clear(&sync_owner);
	k_mutex_unlock(&storage_mutex);
}

int ol_storage_save_photo(const uint8_t *jpeg, size_t size, char name[13])
{
	static unsigned int number;
	char path[40], temp[40];
	struct fs_dirent entry;
	struct fs_file_t file;
	int ret = -ENODEV;

	if (k_mutex_lock(&storage_mutex, K_MSEC(250))) {
		return -EBUSY;
	}
	if (!mounted || atomic_get(&user_power_off)) {
		goto out;
	}
	ret = fs_mkdir(SD_PATH "/DATA");
	if (ret && ret != -EEXIST) {
		goto out;
	}
	for (int i = 0; i < 100000; ++i) {
		number = (number + 1) % 100000;
		snprintk(name, 13, "IMG%05u.JPG", number);
		snprintk(path, sizeof(path), SD_PATH "/DATA/%s", name);
		snprintk(temp, sizeof(temp), SD_PATH "/DATA/IMG%05u.TMP", number);
		ret = fs_stat(path, &entry);
		if (ret == -ENOENT) {
			ret = fs_stat(temp, &entry);
			if (ret == -ENOENT) {
				break;
			}
		}
		if (ret) {
			goto out;
		}
	}
	if (!ret) {
		ret = -ENOSPC;
		goto out;
	}
	fs_file_t_init(&file);
	ret = fs_open(&file, temp, FS_O_CREATE | FS_O_WRITE);
	if (ret) {
		goto out;
	}
	ssize_t bytes = fs_write(&file, jpeg, size);
	ret = bytes < 0 ? bytes : (size_t)bytes != size ? -ENOSPC : fs_sync(&file);
	int closed = fs_close(&file);

	if (!ret) {
		ret = closed ? closed : fs_rename(temp, path);
	}
	if (ret) {
		(void)fs_unlink(temp);
	} else {
		usage_refresh_at = 0;
	}
out:
	if (ret) {
		name[0] = 0;
	}
	k_mutex_unlock(&storage_mutex);
	return ret;
}

int ol_storage_save_manifest(const char *filename, const uint8_t *data, size_t size)
{
	char path[MAX_PATH_LENGTH];
	char temp[MAX_PATH_LENGTH];
	struct fs_file_t file;
	int ret = -ENODEV;

	if (!filename || !data || !size || !safe_filename(filename)) {
		return -EINVAL;
	}
	if (k_mutex_lock(&storage_mutex, K_MSEC(250))) {
		return -EBUSY;
	}
	if (!mounted || atomic_get(&user_power_off)) {
		goto out;
	}
	ret = fs_mkdir(SD_PATH "/DATA");
	if (ret && ret != -EEXIST) {
		goto out;
	}
	if (snprintk(path, sizeof(path), SD_PATH "/DATA/%s", filename) >= sizeof(path) ||
	    snprintk(temp, sizeof(temp), SD_PATH "/DATA/%.20s.TMP", filename) >= sizeof(temp)) {
		ret = -ENOSPC;
		goto out;
	}
	fs_file_t_init(&file);
	ret = fs_open(&file, temp, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret) {
		goto out;
	}
	ssize_t bytes = fs_write(&file, data, size);
	ret = bytes < 0 ? (int)bytes : ((size_t)bytes != size ? -ENOSPC : fs_sync(&file));
	int closed = fs_close(&file);

	if (!ret) {
		ret = closed ? closed : fs_rename(temp, path);
	}
	if (ret) {
		(void)fs_unlink(temp);
	} else {
		usage_refresh_at = 0;
	}
out:
	k_mutex_unlock(&storage_mutex);
	return ret;
}
