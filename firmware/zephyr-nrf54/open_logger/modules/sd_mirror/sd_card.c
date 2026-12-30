/* SPDX-License-Identifier: Apache-2.0 */
#include "sd_card.h"
#ifdef CONFIG_OPEN_LOGGER_SYNC
#include "ol_services.h"
#include "ol_integrated.h"
#endif

#include <errno.h>
#include <ff.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <zephyr/drivers/gpio.h>
#include <zephyr/fs/fs.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/disk_access.h>
#include <zephyr/sys/crc.h>

LOG_MODULE_REGISTER(sd_card, LOG_LEVEL_INF);

#define SD_NODE DT_NODELABEL(open_datalogger)
#define SD_MOUNT_POINT "/SD:"
#define SD_DATA_DIR "/SD:/DATA"
#define SD_TEST_PATH SD_DATA_DIR "/SDWRITE.TXT"
#define SD_RX_TEMP SD_DATA_DIR "/RX_TEMP.BIN"
#define SD_NAME_MAX 64

static K_MUTEX_DEFINE(sd_lock);
#ifdef CONFIG_OPEN_LOGGER_SYNC
/* The logger owns the mount and exclusively leases it to the transfer worker. */
bool sd_card_ready(void)
{
	return ol_storage_mounted();
}
#else
static const struct gpio_dt_spec sd_power = GPIO_DT_SPEC_GET(SD_NODE, sd_power_gpios);
static const struct gpio_dt_spec sd_detect = GPIO_DT_SPEC_GET(SD_NODE, sd_detect_gpios);
static const struct gpio_dt_spec power_5v = GPIO_DT_SPEC_GET(SD_NODE, power_5v_gpios);
static const struct gpio_dt_spec device_power = GPIO_DT_SPEC_GET(SD_NODE, device_power_gpios);

static FATFS fat_fs;
static struct fs_mount_t mount = {
	.type = FS_FATFS,
	.fs_data = &fat_fs,
	.flags = FS_MOUNT_FLAG_NO_FORMAT,
	.mnt_point = SD_MOUNT_POINT,
};


static bool power_ready;
static bool detect_ready;
static bool mounted;
static uint32_t retry_at;
static uint32_t retry_delay_ms = 1000;

#endif
static struct fs_file_t source_file;
static bool source_open;
static uint32_t source_size;
static uint32_t source_offset;

static struct fs_file_t sink_file;
static bool sink_open;
static uint32_t sink_written;
static char sink_final[sizeof(SD_DATA_DIR) + SD_NAME_MAX + 5];

static struct fs_file_t mirror_file;
static bool mirror_open;
static uint32_t mirror_written;
static char mirror_final[sizeof(SD_MIRROR_ROOT) + SD_PATH_MAX + 2];
static char mirror_temp[sizeof(SD_MIRROR_ROOT) + SD_PATH_MAX + 6];

static uint8_t io_buffer[4096];

static bool safe_name(const char *name)
{
	size_t length;

	if (!name || !name[0]) {
		return false;
	}
	length = strlen(name);
	if (length > SD_NAME_MAX || name[0] == '.' || name[length - 1] == ' ' ||
	    strchr(name, '/') || strchr(name, '\\') || strchr(name, ':') ||
	    strstr(name, "..")) {
		return false;
	}
	for (const char *p = name; *p; p++) {
		if ((uint8_t)*p < 0x20 || *p == '*' || *p == '?' || *p == '"' ||
		    *p == '<' || *p == '>' || *p == '|') {
			return false;
		}
	}
	return true;
}

/*
 * Relative path below /SD:. Components are separated by '/', no leading slash,
 * no "." or "..", no empty component, each component <= SD_NAME_MAX.
 */
static bool safe_rel_path(const char *path)
{
	size_t total = 0;
	size_t component = 0;
	const char *p = path;

	if (!path || !path[0] || path[0] == '/' || strchr(path, '\\') ||
	    strchr(path, ':')) {
		return false;
	}
	for (;;) {
		char c = *p;

		if (c == '/' || c == '\0') {
			if (component == 0 || component > SD_NAME_MAX) {
				return false;
			}
			if ((component == 1 && p[-1] == '.') ||
			    (component == 2 && p[-2] == '.' && p[-1] == '.')) {
				return false;
			}
			if (c == '\0') {
				break;
			}
			component = 0;
		} else {
			if ((uint8_t)c < 0x20 || c == '*' || c == '?' || c == '"' ||
			    c == '<' || c == '>' || c == '|') {
				return false;
			}
			component++;
		}
		if (++total >= SD_PATH_MAX) {
			return false;
		}
		p++;
	}
	return true;
}

static int sd_path_join(char *out, size_t capacity, const char *relative)
{
	int length = snprintk(out, capacity, SD_MOUNT_POINT "/%s", relative);

	if (length < 0 || (size_t)length >= capacity) {
		return -ENAMETOOLONG;
	}
	return 0;
}

static int write_all(struct fs_file_t *file, const void *data, size_t length)
{
	ssize_t written = fs_write(file, data, length);

	if (written != (ssize_t)length) {
		return written < 0 ? (int)written : -EIO;
	}
	return 0;
}

/* Caller holds sd_lock. */
static int file_crc_unlocked(const char *relative, uint32_t size, uint32_t *crc)
{
	char path[SD_PATH_MAX + sizeof(SD_MOUNT_POINT) + 2];
	struct fs_file_t file;
	uint32_t offset = 0;
	int ret;

	ret = sd_path_join(path, sizeof(path), relative);
	if (ret) {
		return ret;
	}
	*crc = 0;
	if (!size) {
		return 0;
	}
	fs_file_t_init(&file);
	ret = fs_open(&file, path, FS_O_READ);
	if (ret) {
		return ret;
	}
	while (offset < size) {
#ifdef CONFIG_OPEN_LOGGER_SYNC
		if (ol_sync_cancelled()) {
			ret = -ECANCELED;
			break;
		}
#endif
		size_t chunk = MIN((uint32_t)sizeof(io_buffer), size - offset);
		ssize_t got = fs_read(&file, io_buffer, chunk);

		if (got != (ssize_t)chunk) {
			ret = got < 0 ? (int)got : -EIO;
			break;
		}
		*crc = crc32_ieee_update(*crc, io_buffer, chunk);
		offset += chunk;
	}
	{
		int close_ret = fs_close(&file);

		if (!ret) {
			ret = close_ret;
		}
	}
	return ret;
}

static int mkdir_if_missing(const char *path)
{
	struct fs_dirent info;
	int ret = fs_stat(path, &info);

	if (!ret) {
		return info.type == FS_DIR_ENTRY_DIR ? 0 : -ENOTDIR;
	}
	if (ret != -ENOENT) {
		return ret;
	}
	ret = fs_mkdir(path);
	return ret == -EEXIST ? 0 : ret;
}

static int unlink_if_exists(const char *path)
{
	struct fs_dirent info;
	int ret = fs_stat(path, &info);

	if (ret == -ENOENT) {
		return 0;
	}
	if (ret) {
		return ret;
	}
	ret = fs_unlink(path);
	return ret == -ENOENT ? 0 : ret;
}

static int ensure_data_dir(void)
{
	return mkdir_if_missing(SD_DATA_DIR);
}

#ifndef CONFIG_OPEN_LOGGER_SYNC
static int power_on(void)
{
	int ret;

	if (power_ready) {
		return 0;
	}
	if (!gpio_is_ready_dt(&sd_power) || !gpio_is_ready_dt(&sd_detect) ||
	    !gpio_is_ready_dt(&power_5v) || !gpio_is_ready_dt(&device_power)) {
		return -ENODEV;
	}
	ret = gpio_pin_configure_dt(&power_5v, GPIO_OUTPUT_INACTIVE);
	if (!ret) {
		ret = gpio_pin_configure_dt(&device_power, GPIO_OUTPUT_INACTIVE);
	}
	if (!ret) {
		ret = gpio_pin_set_dt(&power_5v, 1);
	}
	if (!ret) {
		k_msleep(10);
		ret = gpio_pin_set_dt(&device_power, 1);
	}
	if (!ret) {
		k_msleep(10);
		ret = gpio_pin_configure_dt(&sd_power, GPIO_OUTPUT_INACTIVE);
	}
	if (!ret) {
		power_ready = true;
	}
	return ret;
}

int sd_card_init(void)
{
	int ret;
	int level;

	ret = power_on();
	if (ret) {
		return ret;
	}
	if (!detect_ready) {
		ret = gpio_pin_configure_dt(&sd_detect, GPIO_INPUT);
		if (ret) {
			return ret;
		}
		detect_ready = true;
	}
	level = gpio_pin_get_dt(&sd_detect);
	if (level < 0) {
		return level;
	}
	if (level == 0) {
		/* The same polarity that the existing Open Logger firmware uses. */
		return -ENODEV;
	}

	(void)gpio_pin_set_dt(&sd_power, 1);
	k_msleep(50);
	k_mutex_lock(&sd_lock, K_FOREVER);
	mounted = false;
	ret = disk_access_ioctl("SD", DISK_IOCTL_CTRL_INIT, NULL);
	if (!ret) {
		ret = fs_mount(&mount);
	}
	if (ret) {
		(void)disk_access_ioctl("SD", DISK_IOCTL_CTRL_DEINIT, NULL);
		(void)gpio_pin_set_dt(&sd_power, 0);
		LOG_WRN("SD mount failed: %d", ret);
	} else {
		mounted = true;
		retry_at = 0;
		retry_delay_ms = 1000;
		LOG_INF("SD mounted at %s", SD_MOUNT_POINT);
	}
	k_mutex_unlock(&sd_lock);
	return ret;
}

int sd_card_poll(void)
{
	int ret;
	uint32_t now;

	k_mutex_lock(&sd_lock, K_FOREVER);
	if (mounted) {
		k_mutex_unlock(&sd_lock);
		return 0;
	}
	now = k_uptime_get_32();
	if (retry_at && (int32_t)(now - retry_at) < 0) {
		k_mutex_unlock(&sd_lock);
		return -EBUSY;
	}
	k_mutex_unlock(&sd_lock);

	ret = sd_card_init();
	if (ret) {
		retry_at = k_uptime_get_32() + retry_delay_ms;
		retry_delay_ms = MIN(retry_delay_ms * 2, 10000);
	}
	return ret;
}

bool sd_card_ready(void)
{
	return mounted;
}

#endif
int sd_card_space(uint32_t *total_kib, uint32_t *free_kib)
{
	struct fs_statvfs stats;
	int ret;

	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!sd_card_ready()) {
		k_mutex_unlock(&sd_lock);
		return -ENODEV;
	}
	ret = fs_statvfs(SD_MOUNT_POINT, &stats);
	if (!ret) {
		*total_kib = MIN((uint64_t)stats.f_blocks * stats.f_frsize / 1024, UINT32_MAX);
		*free_kib = MIN((uint64_t)stats.f_bfree * stats.f_frsize / 1024, UINT32_MAX);
	}
	k_mutex_unlock(&sd_lock);
	return ret;
}

#ifndef CONFIG_OPEN_LOGGER_SYNC
static uint8_t pattern_byte(uint32_t offset)
{
	return (uint8_t)((offset * 131u) + (offset >> 8) + 0x5a);
}

int sd_card_selftest(size_t bytes, struct sd_test_result *result)
{
	uint32_t offset = 0;
	uint32_t remaining = bytes;
	int64_t started;
	int ret = 0;

	if (!bytes) {
		return -EINVAL;
	}
	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!sd_card_ready()) {
		k_mutex_unlock(&sd_lock);
		return -ENODEV;
	}
	ret = ensure_data_dir();
	if (ret) {
		goto out;
	}
	started = k_uptime_get();
	fs_file_t_init(&sink_file);
	ret = fs_open(&sink_file, SD_TEST_PATH, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret) {
		goto out;
	}
	while (remaining) {
		size_t chunk = MIN(sizeof(io_buffer), remaining);
		ssize_t written;

		for (size_t i = 0; i < chunk; i++) {
			io_buffer[i] = pattern_byte(offset + i);
		}
		written = fs_write(&sink_file, io_buffer, chunk);
		if (written != (ssize_t)chunk) {
			ret = written < 0 ? (int)written : -EIO;
			(void)fs_close(&sink_file);
			goto out;
		}
		offset += chunk;
		remaining -= chunk;
	}
	result->write_ms = k_uptime_get() - started;
	ret = fs_sync(&sink_file);
	{
		int close_ret = fs_close(&sink_file);
		if (!ret) {
			ret = close_ret;
		}
	}
	if (ret) {
		goto out;
	}

	started = k_uptime_get();
	offset = 0;
	fs_file_t_init(&sink_file);
	ret = fs_open(&sink_file, SD_TEST_PATH, FS_O_READ);
	if (ret) {
		goto out;
	}
	while (offset < bytes) {
		size_t chunk = MIN(sizeof(io_buffer), bytes - offset);
		ssize_t got = fs_read(&sink_file, io_buffer, chunk);

		if (got != (ssize_t)chunk) {
			ret = got < 0 ? (int)got : -EIO;
			(void)fs_close(&sink_file);
			goto out;
		}
		for (size_t i = 0; i < chunk; i++) {
			if (io_buffer[i] != pattern_byte(offset + i)) {
				LOG_ERR("SDTEST mismatch at byte %u: 0x%02x != 0x%02x",
					offset + i, io_buffer[i], pattern_byte(offset + i));
				ret = -EBADMSG;
				(void)fs_close(&sink_file);
				goto out;
			}
		}
		offset += chunk;
	}
	result->verify_ms = k_uptime_get() - started;
	ret = fs_close(&sink_file);
	if (ret) {
		goto out;
	}
	result->bytes = bytes;
	{
		struct fs_statvfs stats;

		if (!fs_statvfs(SD_MOUNT_POINT, &stats)) {
			result->total_kib = MIN((uint64_t)stats.f_blocks * stats.f_frsize / 1024,
						 UINT32_MAX);
			result->free_kib = MIN((uint64_t)stats.f_bfree * stats.f_frsize / 1024,
						UINT32_MAX);
		} else {
			result->total_kib = 0;
			result->free_kib = 0;
		}
	}
	LOG_INF("SDTEST: PASS file=%s bytes=%u write=%ums (%u KiB/s) verify=%ums free=%u KiB",
		SD_TEST_PATH, bytes, result->write_ms,
		result->write_ms ? (unsigned int)(((uint64_t)bytes * 1000) /
						 (result->write_ms * 1024)) : 0,
		result->verify_ms, result->free_kib);
out:
	if (ret) {
		LOG_ERR("SDTEST: FAIL ret=%d after %u bytes; file=%s", ret, offset, SD_TEST_PATH);
	}
	k_mutex_unlock(&sd_lock);
	return ret;
}

#endif
int sd_source_open_path(const char *relative, uint32_t *size)
{
	char path[SD_PATH_MAX + sizeof(SD_MOUNT_POINT) + 2];
	struct fs_dirent info;
	int ret;

	if (!safe_rel_path(relative)) {
		return -EINVAL;
	}
	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!sd_card_ready()) {
		ret = -ENODEV;
		goto out;
	}
	if (source_open) {
		(void)fs_close(&source_file);
		source_open = false;
	}
	ret = sd_path_join(path, sizeof(path), relative);
	if (ret) {
		goto out;
	}
	ret = fs_stat(path, &info);
	if (ret) {
		goto out;
	}
	if (info.type != FS_DIR_ENTRY_FILE) {
		ret = -EISDIR;
		goto out;
	}
	if (info.size > UINT32_MAX) {
		ret = -EFBIG;
		goto out;
	}
	fs_file_t_init(&source_file);
	ret = fs_open(&source_file, path, FS_O_READ);
	if (!ret) {
		source_open = true;
		source_size = info.size;
		source_offset = 0;
		*size = source_size;
		LOG_INF("Source file %s, %u bytes", path, source_size);
	}
out:
	k_mutex_unlock(&sd_lock);
	return ret;
}

int sd_source_open(const char *name, uint32_t *size)
{
	char relative[sizeof("DATA/") + SD_NAME_MAX];
	int length;

	if (!safe_name(name)) {
		return -EINVAL;
	}
	length = snprintk(relative, sizeof(relative), "DATA/%s", name);
	if (length < 0 || (size_t)length >= sizeof(relative)) {
		return -ENAMETOOLONG;
	}
	return sd_source_open_path(relative, size);
}

int sd_source_read(void *buffer, size_t length)
{
	ssize_t got;
	int ret = 0;

	if (!length) {
		return 0;
	}

	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!source_open) {
		ret = -ENOENT;
		goto out;
	}
	if (length > source_size - source_offset) {
		ret = -EINVAL;
		goto out;
	}
	got = fs_read(&source_file, buffer, length);
	if (got != (ssize_t)length) {
		ret = got < 0 ? (int)got : -EIO;
		goto out;
	}
	source_offset += length;
out:
	k_mutex_unlock(&sd_lock);
	return ret;
}

int sd_source_seek(uint32_t offset)
{
	int ret = 0;

	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!source_open) {
		ret = -ENOENT;
		goto out;
	}
	if (offset > source_size) {
		ret = -EINVAL;
		goto out;
	}
	ret = fs_seek(&source_file, offset, FS_SEEK_SET);
	if (!ret) {
		source_offset = offset;
	}
out:
	k_mutex_unlock(&sd_lock);
	return ret;
}

void sd_source_close(void)
{
	k_mutex_lock(&sd_lock, K_FOREVER);
	if (source_open) {
		(void)fs_close(&source_file);
		source_open = false;
	}
	k_mutex_unlock(&sd_lock);
}

int sd_source_create_demo(const char *name, uint32_t bytes)
{
	char path[sizeof(SD_DATA_DIR) + SD_NAME_MAX + 1];
	char line[64];
	struct fs_dirent info;
	struct fs_file_t file;
	uint32_t produced = 0;
	uint32_t filled = 0;
	unsigned int line_number = 0;
	int ret;

	if (!safe_name(name) || !bytes) {
		return -EINVAL;
	}
	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!sd_card_ready()) {
		k_mutex_unlock(&sd_lock);
		return -ENODEV;
	}
	ret = snprintk(path, sizeof(path), SD_DATA_DIR "/%s", name);
	if (ret < 0 || (size_t)ret >= sizeof(path)) {
		ret = -ENAMETOOLONG;
		goto out;
	}
	ret = fs_stat(path, &info);
	if (!ret) {
		ret = 0;
		goto out;
	}
	if (ret != -ENOENT) {
		goto out;
	}
	ret = ensure_data_dir();
	if (ret) {
		goto out;
	}
	fs_file_t_init(&file);
	ret = fs_open(&file, path, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret) {
		goto out;
	}
	while (produced < bytes) {
		int length = snprintk(line, sizeof(line), "DEMO_A,%u,%u\n", line_number,
				      line_number * 17);
		size_t take;

		if (length < 0) {
			ret = -EIO;
			break;
		}
		take = MIN((size_t)length, bytes - produced);
		if (filled + take > sizeof(io_buffer)) {
			ssize_t written = fs_write(&file, io_buffer, filled);

			if (written != (ssize_t)filled) {
				ret = written < 0 ? (int)written : -EIO;
				break;
			}
			filled = 0;
		}
		memcpy(io_buffer + filled, line, take);
		filled += take;
		produced += take;
		line_number++;
	}
	if (!ret && filled) {
		ssize_t written = fs_write(&file, io_buffer, filled);

		if (written != (ssize_t)filled) {
			ret = written < 0 ? (int)written : -EIO;
		}
	}
	if (!ret) {
		ret = fs_sync(&file);
	}
	{
		int close_ret = fs_close(&file);

		if (!ret) {
			ret = close_ret;
		}
	}
	if (!ret) {
		LOG_INF("Created demo source %s, %u bytes (file was absent)", path, bytes);
	}
out:
	k_mutex_unlock(&sd_lock);
	return ret;
}

static int mkdir_relative_unlocked(const char *relative)
{
	char path[SD_PATH_MAX + sizeof(SD_MOUNT_POINT) + 2];
	int ret;

	if (!safe_rel_path(relative)) {
		return -EINVAL;
	}
	ret = sd_path_join(path, sizeof(path), relative);
	if (ret) {
		return ret;
	}
	return mkdir_if_missing(path);
}

static int mkdir_components_unlocked(const char *root, const char *relative_dir)
{
	char path[sizeof(SD_MIRROR_ROOT) + SD_PATH_MAX + 2];
	char work[SD_PATH_MAX];
	int ret;

	ret = snprintk(path, sizeof(path), "%s", root);
	if (ret < 0 || (size_t)ret >= sizeof(path)) {
		return -ENAMETOOLONG;
	}
	ret = mkdir_if_missing(path);
	if (ret) {
		return ret;
	}
	if (!relative_dir || !relative_dir[0]) {
		return 0;
	}
	if (!safe_rel_path(relative_dir)) {
		return -EINVAL;
	}
	ret = snprintk(work, sizeof(work), "%s", relative_dir);
	if (ret < 0 || (size_t)ret >= sizeof(work)) {
		return -ENAMETOOLONG;
	}
	for (char *p = work; ; p++) {
		if (*p == '/' || *p == '\0') {
			char saved = *p;
			char full[sizeof(SD_MIRROR_ROOT) + SD_PATH_MAX + 2];

			*p = '\0';
			if (work[0]) {
				int length = snprintk(full, sizeof(full), "%s/%s", root, work);

				if (length < 0 || (size_t)length >= sizeof(full)) {
					return -ENAMETOOLONG;
				}
				ret = mkdir_if_missing(full);
				if (ret) {
					return ret;
				}
			}
			*p = saved;
			if (!saved) {
				break;
			}
		}
	}
	return 0;
}

static int mirror_prepare_parent_unlocked(const char *relative_file)
{
	char parent[SD_PATH_MAX];
	const char *slash = strrchr(relative_file, '/');
	size_t length;

	if (!slash) {
		return mkdir_components_unlocked(SD_MIRROR_ROOT, "");
	}
	length = (size_t)(slash - relative_file);
	if (length >= sizeof(parent)) {
		return -ENAMETOOLONG;
	}
	memcpy(parent, relative_file, length);
	parent[length] = '\0';
	return mkdir_components_unlocked(SD_MIRROR_ROOT, parent);
}

static int verify_file_unlocked(const char *path, uint32_t expected_size,
				uint32_t expected_crc)
{
	struct fs_dirent info;
	struct fs_file_t file;
	uint32_t offset = 0;
	uint32_t crc = 0;
	int ret;

	ret = fs_stat(path, &info);
	if (ret) {
		return ret;
	}
	if (info.size != expected_size) {
		return -EMSGSIZE;
	}
	fs_file_t_init(&file);
	ret = fs_open(&file, path, FS_O_READ);
	if (ret) {
		return ret;
	}
	while (offset < expected_size) {
#ifdef CONFIG_OPEN_LOGGER_SYNC
		if (ol_sync_cancelled()) {
			ret = -ECANCELED;
			break;
		}
#endif
		size_t chunk = MIN((uint32_t)sizeof(io_buffer), expected_size - offset);
		ssize_t got = fs_read(&file, io_buffer, chunk);

		if (got != (ssize_t)chunk) {
			ret = got < 0 ? (int)got : -EIO;
			break;
		}
		crc = crc32_ieee_update(crc, io_buffer, chunk);
		offset += chunk;
	}
	{
		int close_ret = fs_close(&file);

		if (!ret) {
			ret = close_ret;
		}
	}
	if (!ret && crc != expected_crc) {
		ret = -EBADMSG;
	}
	return ret;
}

static int write_inventory(uint32_t *total_bytes, uint32_t *file_count, bool hashes)
{
	static char directories[16][SD_PATH_MAX];
	char manifest_path[SD_PATH_MAX + sizeof(SD_MOUNT_POINT) + 2];
	char line[SD_PATH_MAX + 80];
	struct fs_file_t file;
	uint32_t total = 0;
	uint32_t count = 0;
	int top = 1;
	int ret;

	if (!total_bytes || !file_count) {
		return -EINVAL;
	}
	directories[0][0] = '\0';
	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!sd_card_ready()) {
		ret = -ENODEV;
		goto out;
	}
	ret = mkdir_relative_unlocked("SYNC_META");
	if (ret) {
		goto out;
	}
	ret = sd_path_join(manifest_path, sizeof(manifest_path), SD_MANIFEST_REL);
	if (ret) {
		goto out;
	}
	fs_file_t_init(&file);
	ret = fs_open(&file, manifest_path, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret) {
		goto out;
	}
	{
		int length = snprintk(line, sizeof(line), "V%u\nSITE=%s\n",
				      hashes ? 1u : 2u, SD_SITE_ID);

		if (length < 0 || (size_t)length >= sizeof(line)) {
			ret = -ENAMETOOLONG;
		} else {
			ret = write_all(&file, line, length);
		}
	}
	while (!ret && top > 0) {
		char relative_dir[SD_PATH_MAX];
		char dir_path[SD_PATH_MAX + sizeof(SD_MOUNT_POINT) + 2];
		struct fs_dir_t dir;
		struct fs_dirent entry;

		strncpy(relative_dir, directories[--top], sizeof(relative_dir) - 1);
		relative_dir[sizeof(relative_dir) - 1] = '\0';
		if (relative_dir[0]) {
			ret = sd_path_join(dir_path, sizeof(dir_path), relative_dir);
		} else {
			int length = snprintk(dir_path, sizeof(dir_path), "%s",
					      SD_MOUNT_POINT);

			ret = (length < 0 || (size_t)length >= sizeof(dir_path)) ?
				      -ENAMETOOLONG : 0;
		}
		if (ret) {
			break;
		}
		fs_dir_t_init(&dir);
		ret = fs_opendir(&dir, dir_path);
		if (ret) {
			LOG_WRN("Manifest: cannot open %s: %d", dir_path, ret);
			break;
		}
		for (;;) {
			char relative[SD_PATH_MAX];
			int length;

			ret = fs_readdir(&dir, &entry);
			if (ret) {
				if (ret == -ENOENT) {
					ret = 0;
				}
				break;
			}
			if (!entry.name[0]) {
				break;
			}
			if (!strcmp(entry.name, ".") || !strcmp(entry.name, "..")) {
				continue;
			}
#ifdef CONFIG_OPEN_LOGGER_SYNC
			if (ol_sync_cancelled()) {
				ret = -ECANCELED;
				break;
			}
			if (!relative_dir[0] && (!strcasecmp(entry.name, SD_MIRROR_DIR) ||
			    !strcasecmp(entry.name, SD_META_DIR))) {
				continue;
			}
#endif
			if (!relative_dir[0] &&
			    (!strcasecmp(entry.name, "SYNC_META") ||
			     !strcasecmp(entry.name, "System Volume Information") ||
			     !strcasecmp(entry.name, "$RECYCLE.BIN"))) {
				continue;
			}
			if (relative_dir[0]) {
				length = snprintk(relative, sizeof(relative), "%s/%s",
						  relative_dir, entry.name);
			} else {
				length = snprintk(relative, sizeof(relative), "%s",
						  entry.name);
			}
			if (length < 0 || (size_t)length >= sizeof(relative) ||
			    !safe_rel_path(relative)) {
				LOG_WRN("Manifest: invalid path for %s", entry.name);
				ret = -ENAMETOOLONG;
				break;
			}
			if (entry.type == FS_DIR_ENTRY_DIR) {
				length = snprintk(line, sizeof(line), "D\t%s\n", relative);
				if (length < 0 || (size_t)length >= sizeof(line)) {
					ret = -ENAMETOOLONG;
					break;
				}
				ret = write_all(&file, line, length);
				if (ret) {
					break;
				}
				if (top < (int)ARRAY_SIZE(directories)) {
					strncpy(directories[top], relative,
						sizeof(directories[top]) - 1);
					directories[top][sizeof(directories[top]) - 1] = '\0';
					top++;
				} else {
					LOG_WRN("Manifest: directory limit at %s", relative);
					ret = -E2BIG;
					break;
				}
			} else if (entry.type == FS_DIR_ENTRY_FILE) {
				uint32_t crc = 0xffffffffu;

				if (entry.size > UINT32_MAX) {
					LOG_WRN("Manifest: file too large, skip %s", relative);
					continue;
				}
				/* V2 obtains the actual CRCs in bounded pages or together
				 * with data, so OPEN never scans file contents. */
				crc = 0;
				ret = hashes ? file_crc_unlocked(relative, (uint32_t)entry.size, &crc) : 0;
				if (ret) {
					LOG_WRN("Manifest: CRC unavailable for %s", relative);
					break;
				}
				length = snprintk(line, sizeof(line), "F\t%s\t%u\t%08x\n",
						  relative, (unsigned int)entry.size, crc);
				if (length < 0 || (size_t)length >= sizeof(line)) {
					ret = -ENAMETOOLONG;
					break;
				}
				ret = write_all(&file, line, length);
				if (ret) {
					break;
				}
				if (UINT32_MAX - total < entry.size) {
					ret = -EFBIG;
					break;
				}
				total += entry.size;
				count++;
			}
		}
		(void)fs_closedir(&dir);
	}
	if (!ret) {
		int length = snprintk(line, sizeof(line), "TOTAL=%u\nCOUNT=%u\n", total,
				      count);

		if (length < 0 || (size_t)length >= sizeof(line)) {
			ret = -ENAMETOOLONG;
		} else {
			ret = write_all(&file, line, length);
		}
	}
	if (!ret) {
		ret = fs_sync(&file);
	}
	{
		int close_ret = fs_close(&file);

		if (!ret) {
			ret = close_ret;
		}
	}
	if (!ret) {
		LOG_INF("Manifest: %u files, %u bytes -> %s", count, total, manifest_path);
		*total_bytes = total;
		*file_count = count;
	}
out:
	k_mutex_unlock(&sd_lock);
	if (ret) {
		LOG_ERR("Manifest creation failed: %d", ret);
	}
	return ret;
}

int sd_manifest_create(uint32_t *total_bytes, uint32_t *file_count)
{
	return write_inventory(total_bytes, file_count, true);
}

int sd_inventory_create(uint32_t *total_bytes, uint32_t *file_count)
{
	return write_inventory(total_bytes, file_count, false);
}

int sd_mirror_mkdir(const char *relative)
{
	int ret;

	if (!safe_rel_path(relative)) {
		return -EINVAL;
	}
	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!sd_card_ready()) {
		ret = -ENODEV;
	} else {
		ret = mkdir_components_unlocked(SD_MIRROR_ROOT, relative);
	}
	k_mutex_unlock(&sd_lock);
	return ret;
}

int sd_mirror_begin(const char *relative)
{
	struct fs_file_t *file = &mirror_file;
	int ret;

	if (!safe_rel_path(relative)) {
		return -EINVAL;
	}
	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!sd_card_ready()) {
		ret = -ENODEV;
		goto out;
	}
	if (mirror_open) {
		ret = -EBUSY;
		goto out;
	}
	ret = mirror_prepare_parent_unlocked(relative);
	if (ret) {
		goto out;
	}
	ret = snprintk(mirror_final, sizeof(mirror_final), "%s/%s", SD_MIRROR_ROOT,
		       relative);
	if (ret < 0 || (size_t)ret >= sizeof(mirror_final)) {
		ret = -ENAMETOOLONG;
		goto out;
	}
	ret = snprintk(mirror_temp, sizeof(mirror_temp), "%s.part", mirror_final);
	if (ret < 0 || (size_t)ret >= sizeof(mirror_temp)) {
		ret = -ENAMETOOLONG;
		goto out;
	}
	fs_file_t_init(file);
	ret = fs_open(file, mirror_temp, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret) {
		goto out;
	}
	mirror_open = true;
	mirror_written = 0;
	LOG_INF("Mirror: writing %s", mirror_final);
out:
	k_mutex_unlock(&sd_lock);
	return ret;
}

int sd_mirror_write(const void *buffer, size_t length)
{
	int ret = 0;

	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!mirror_open) {
		ret = -ENOENT;
		goto out;
	}
	ret = write_all(&mirror_file, buffer, length);
	if (!ret) {
		mirror_written += length;
	}
out:
	k_mutex_unlock(&sd_lock);
	return ret;
}

int sd_mirror_finish(uint32_t expected_size, uint32_t expected_crc)
{
	int ret;

	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!mirror_open) {
		ret = -ENOENT;
		goto out;
	}
	if (mirror_written != expected_size) {
		ret = -EMSGSIZE;
		goto out;
	}
	ret = fs_sync(&mirror_file);
	{
		int close_ret = fs_close(&mirror_file);

		mirror_open = false;
		if (!ret) {
			ret = close_ret;
		}
	}
	if (ret) {
		goto out;
	}
	ret = verify_file_unlocked(mirror_temp, expected_size, expected_crc);
	if (ret) {
		LOG_ERR("Mirror: read-back verify failed for %s: %d", mirror_temp, ret);
		goto out;
	}
	{
		int unlink_ret = unlink_if_exists(mirror_final);

		if (unlink_ret) {
			ret = unlink_ret;
			goto out;
		}
	}
	ret = fs_rename(mirror_temp, mirror_final);
	if (ret) {
		LOG_ERR("Mirror: rename %s -> %s failed: %d", mirror_temp, mirror_final,
			ret);
		goto out;
	}
	LOG_INF("MIRROR: VERIFY PASS %s, %u bytes, CRC32=0x%08x", mirror_final,
		expected_size, expected_crc);
	mirror_temp[0] = '\0';
out:
	k_mutex_unlock(&sd_lock);
	return ret;
}

void sd_mirror_abort(void)
{
	k_mutex_lock(&sd_lock, K_FOREVER);
	if (mirror_open) {
		(void)fs_close(&mirror_file);
		mirror_open = false;
	}
	if (mirror_temp[0]) {
		(void)unlink_if_exists(mirror_temp);
		mirror_temp[0] = '\0';
	}
	k_mutex_unlock(&sd_lock);
}

int sd_mirror_verify_file(const char *relative, uint32_t expected_size,
			  uint32_t expected_crc)
{
	char path[sizeof(SD_MIRROR_ROOT) + SD_PATH_MAX + 2];
	int ret;

	if (!safe_rel_path(relative)) {
		return -EINVAL;
	}
	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!sd_card_ready()) {
		ret = -ENODEV;
		goto out;
	}
	ret = snprintk(path, sizeof(path), "%s/%s", SD_MIRROR_ROOT, relative);
	if (ret < 0 || (size_t)ret >= sizeof(path)) {
		ret = -ENAMETOOLONG;
		goto out;
	}
	ret = verify_file_unlocked(path, expected_size, expected_crc);
out:
	k_mutex_unlock(&sd_lock);
	return ret;
}

static int read_line(struct fs_file_t *file, char *line, size_t capacity)
{
	size_t used = 0;
	char c;
	ssize_t got;

	for (;;) {
		got = fs_read(file, &c, 1);
		if (got == 0) {
			break;
		}
		if (got < 0) {
			return (int)got;
		}
		if (c == '\r') {
			continue;
		}
		if (c == '\n') {
			break;
		}
		if (used + 1 >= capacity) {
			while (fs_read(file, &c, 1) == 1 && c != '\n') {
				/* discard the rest of this oversized line */
			}
			return -ENAMETOOLONG;
		}
		line[used++] = c;
	}
	line[used] = '\0';
	return used ? 1 : 0;
}

int sd_state_load(struct sd_sync_entry *entries, size_t max, size_t *count)
{
	char line[SD_PATH_MAX + 48];
	struct fs_file_t file;
	size_t used = 0;
	int ret;

	if (!entries || !count) {
		return -EINVAL;
	}
	*count = 0;
	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!sd_card_ready()) {
		ret = -ENODEV;
		goto out;
	}
	LOG_INF("State file: %s", SD_STATE_PATH);
	fs_file_t_init(&file);
	ret = fs_open(&file, SD_STATE_PATH, FS_O_READ);
	if (ret == -ENOENT) {
		ret = 0;
		goto out;
	}
	if (ret) {
		goto out;
	}
	for (;;) {
		char *first;
		char *second;
		char *end;

		ret = read_line(&file, line, sizeof(line));
		if (ret <= 0) {
			break;
		}
		if (!line[0]) {
			continue;
		}
		first = strchr(line, '\t');
		if (!first) {
			continue;
		}
		second = strchr(first + 1, '\t');
		if (!second) {
			continue;
		}
		*first = '\0';
		*second = '\0';
		if (!safe_rel_path(line) || used >= max) {
			if (used >= max) {
				ret = -ENOSPC;
				break;
			}
			continue;
		}
		strncpy(entries[used].path, line, sizeof(entries[used].path) - 1);
		entries[used].path[sizeof(entries[used].path) - 1] = '\0';
		entries[used].size = (uint32_t)strtoul(first + 1, &end, 10);
		entries[used].crc = (uint32_t)strtoul(second + 1, &end, 16);
		used++;
	}
	{
		int close_ret = fs_close(&file);

		if (ret <= 0 && close_ret) {
			ret = close_ret;
		}
	}
	if (ret > 0) {
		ret = 0;
	}
	*count = used;
out:
	k_mutex_unlock(&sd_lock);
	return ret;
}

int sd_state_save(const struct sd_sync_entry *entries, size_t count)
{
	char temp_path[sizeof(SD_STATE_PATH) + 5];
	char line[SD_PATH_MAX + 48];
	struct fs_file_t file;
	int ret;

	if (!entries && count) {
		return -EINVAL;
	}
	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!sd_card_ready()) {
		ret = -ENODEV;
		goto out;
	}
	ret = mkdir_components_unlocked(SD_MIRROR_ROOT, SD_META_DIR);
	if (ret) {
		goto out;
	}
	snprintk(temp_path, sizeof(temp_path), "%s.tmp", SD_STATE_PATH);
	fs_file_t_init(&file);
	ret = fs_open(&file, temp_path, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret) {
		goto out;
	}
	for (size_t i = 0; i < count && !ret; i++) {
		int length = snprintk(line, sizeof(line), "%s\t%u\t%08x\n",
				      entries[i].path, entries[i].size, entries[i].crc);

		if (length < 0 || (size_t)length >= sizeof(line)) {
			ret = -ENAMETOOLONG;
		} else {
			ret = write_all(&file, line, length);
		}
	}
	if (!ret) {
		ret = fs_sync(&file);
	}
	{
		int close_ret = fs_close(&file);

		if (!ret) {
			ret = close_ret;
		}
	}
	if (!ret) {
		int unlink_ret = unlink_if_exists(SD_STATE_PATH);

		if (unlink_ret) {
			ret = unlink_ret;
		}
	}
	if (!ret) {
		ret = fs_rename(temp_path, SD_STATE_PATH);
	}
out:
	k_mutex_unlock(&sd_lock);
	return ret;
}

int sd_report_write(const char *text)
{
	struct fs_file_t file;
	int ret;

	if (!text) {
		return -EINVAL;
	}
	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!sd_card_ready()) {
		ret = -ENODEV;
		goto out;
	}
	ret = mkdir_components_unlocked(SD_MIRROR_ROOT, SD_META_DIR);
	if (ret) {
		goto out;
	}
	fs_file_t_init(&file);
	ret = fs_open(&file, SD_REPORT_PATH, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret) {
		goto out;
	}
	ret = write_all(&file, text, strlen(text));
	if (!ret) {
		ret = fs_sync(&file);
	}
	{
		int close_ret = fs_close(&file);

		if (!ret) {
			ret = close_ret;
		}
	}
out:
	k_mutex_unlock(&sd_lock);
	return ret;
}

int sd_sink_begin(const char *source_name, char *final_name, size_t capacity)
{
	const char *extension;
	size_t stem_length;
	struct fs_dirent info;
	int ret;

	if (!safe_name(source_name) || capacity < 2) {
		return -EINVAL;
	}
	extension = strrchr(source_name, '.');
	stem_length = extension ? (size_t)(extension - source_name) : strlen(source_name);
	if (stem_length == 0 || stem_length + 4 + (extension ? strlen(extension) : 0) >
	    SD_NAME_MAX) {
		return -ENAMETOOLONG;
	}
	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!sd_card_ready()) {
		ret = -ENODEV;
		goto out;
	}
	if (sink_open) {
		ret = -EBUSY;
		goto out;
	}
	ret = ensure_data_dir();
	if (ret) {
		goto out;
	}
	/* Prefer the original name; add _NNN only when that file already exists. */
	ret = snprintk(sink_final, sizeof(sink_final), SD_DATA_DIR "/%s", source_name);
	if (ret < 0 || (size_t)ret >= sizeof(sink_final)) {
		ret = -ENAMETOOLONG;
		goto out;
	}
	ret = fs_stat(sink_final, &info);
	if (ret == 0) {
		bool selected = false;

		for (unsigned int index = 1; index <= 999; index++) {
			ret = snprintk(sink_final, sizeof(sink_final),
				       SD_DATA_DIR "/%.*s_%03u%s", (int)stem_length, source_name,
				       index, extension ? extension : "");
			if (ret < 0 || (size_t)ret >= sizeof(sink_final)) {
				ret = -ENAMETOOLONG;
				goto out;
			}
			ret = fs_stat(sink_final, &info);
			if (ret == -ENOENT) {
				selected = true;
				break;
			}
			if (ret) {
				goto out;
			}
		}
		if (!selected) {
			ret = -ENOSPC;
			goto out;
		}
	} else if (ret != -ENOENT) {
		goto out;
	}
	fs_file_t_init(&sink_file);
	ret = fs_open(&sink_file, SD_RX_TEMP, FS_O_CREATE | FS_O_WRITE | FS_O_TRUNC);
	if (ret) {
		goto out;
	}
	sink_open = true;
	sink_written = 0;
	strncpy(final_name, strrchr(sink_final, '/') + 1, capacity - 1);
	final_name[capacity - 1] = '\0';
	LOG_INF("Receive target %s", sink_final);
out:
	k_mutex_unlock(&sd_lock);
	return ret;
}

int sd_sink_write(const void *buffer, size_t length)
{
	ssize_t written;
	int ret = 0;

	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!sink_open) {
		ret = -ENOENT;
		goto out;
	}
	written = fs_write(&sink_file, buffer, length);
	if (written != (ssize_t)length) {
		ret = written < 0 ? (int)written : -EIO;
		goto out;
	}
	sink_written += length;
out:
	k_mutex_unlock(&sd_lock);
	return ret;
}

int sd_sink_finish(uint32_t expected_size)
{
	int ret = 0;

	k_mutex_lock(&sd_lock, K_FOREVER);
	if (!sink_open) {
		ret = -ENOENT;
		goto out;
	}
	if (sink_written != expected_size) {
		LOG_ERR("Receive size mismatch: wrote %u, expected %u", sink_written, expected_size);
		ret = -EMSGSIZE;
		goto out;
	}
	ret = fs_sync(&sink_file);
	if (ret) {
		goto out;
	}
	ret = fs_close(&sink_file);
	sink_open = false;
	if (ret) {
		goto out;
	}
	ret = fs_rename(SD_RX_TEMP, sink_final);
	if (!ret) {
		LOG_INF("SD file committed: %s, %u bytes", sink_final, sink_written);
	}
out:
	k_mutex_unlock(&sd_lock);
	return ret;
}

void sd_sink_abort(void)
{
	k_mutex_lock(&sd_lock, K_FOREVER);
	if (sink_open) {
		(void)fs_close(&sink_file);
		sink_open = false;
		LOG_WRN("Receive aborted after %u bytes; %s remains", sink_written, SD_RX_TEMP);
	}
	k_mutex_unlock(&sd_lock);
}