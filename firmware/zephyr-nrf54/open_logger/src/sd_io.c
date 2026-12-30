/* SPDX-License-Identifier: Apache-2.0 */
/* The sync worker holds the SD lease for both file transfer and the
 * standalone speed test. A test file is created exclusively, never reused. */
#include "ol_sd_io.h"
#include "sd_card.h"
#include <errno.h>
#include <ff.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/printk.h>

BUILD_ASSERT(FF_USE_EXPAND && !FF_FS_TINY);
BUILD_ASSERT(OL_SD_BATCH % OL_SD_BUF == 0);

int ol_sd_allocate(struct fs_file_t *file, uint32_t size, struct ol_sd_stats *stats)
{
	if (!size) return 0;
	if (!file->filep || !file->mp || file->mp->type != FS_FATFS) return -EINVAL;
	FIL *fp = file->filep;
	if (f_size(fp) != 0 || f_tell(fp) != 0) return -EINVAL;

	uint32_t start = k_uptime_get_32();
	FRESULT rc = f_expand(fp, size, 1);
	stats->alloc_ms += k_uptime_get_32() - start;
	if (rc == FR_OK) {
		stats->reserved++;
		return 0;
	}
	/* A fragmented card can still hold the file. Never mask an I/O error. */
	if (rc == FR_DENIED) {
		stats->fallback++;
		return 0;
	}
	return rc == FR_TIMEOUT ? -ETIMEDOUT : -EIO;
}

int ol_sd_write(struct fs_file_t *file, const uint8_t *buf, size_t len, struct ol_sd_stats *stats)
{
	uint32_t start = k_uptime_get_32();
	ssize_t n = fs_write(file, buf, len);
	stats->write_ms += k_uptime_get_32() - start;
	if (n > 0) stats->written_bytes += n;
	return n < 0 ? n : n == len ? 0 : -ENOSPC;
}

int ol_sd_read(struct fs_file_t *file, uint8_t *buf, size_t len, struct ol_sd_stats *stats)
{
	uint32_t start = k_uptime_get_32();
	ssize_t n = fs_read(file, buf, len);
	stats->read_ms += k_uptime_get_32() - start;
	if (n > 0) stats->read_bytes += n;
	return n < 0 ? n : n == len ? 0 : -EIO;
}

int ol_sd_sync(struct fs_file_t *file, struct ol_sd_stats *stats)
{
	uint32_t start = k_uptime_get_32();
	int rc = fs_sync(file);
	stats->sync_ms += k_uptime_get_32() - start;
	stats->syncs++;
	return rc;
}

static int create_temp(char *path, size_t cap)
{
	int ret = fs_mkdir("/SD:/SYNC_META");
	if (ret && ret != -EEXIST) return ret;
	for (unsigned int i = 0; i < 100; i++) {
		FIL file;
		snprintk(path, cap, "/SD:/SYNC_META/OLSD%02u.TMP", i);
		FRESULT fr = f_open(&file, path + 1, FA_CREATE_NEW | FA_WRITE);
		if (fr == FR_EXIST) continue;
		if (fr != FR_OK) return -EIO;
		if (f_close(&file) == FR_OK) return 0;
		(void)fs_unlink(path);
		return -EIO;
	}
	return -EEXIST;
}

int ol_sd_bench_run(struct ol_sd_test *test, uint8_t *buf,
		    bool (*notify)(const struct ol_sd_test *test))
{
	struct fs_file_t file;
	char path[48];
	uint32_t capacity, free_kib;
	int ret = sd_card_space(&capacity, &free_kib);

	if (ret) return ret;
	if (free_kib < test->size / 1024 + 1024) return -ENOSPC;
	ret = create_temp(path, sizeof(path));
	if (ret) return ret;
	uint32_t expected = 0;
	for (int pass = 0; !ret && pass < 2; pass++) {
		fs_file_t_init(&file);
		ret = fs_open(&file, path, pass ? FS_O_READ : FS_O_WRITE);
		if (ret) break;
		if (!pass) ret = ol_sd_allocate(&file, test->size, &test->io);
		test->phase = pass ? OL_SD_READ : OL_SD_WRITE;
		uint32_t crc = 0, rand = 0xa54cc097;
		for (uint32_t pos = 0; !ret && pos < test->size; pos += OL_SD_BUF) {
			if (!notify(test)) {
				ret = -ECANCELED;
				break;
			}
			if (pass) ret = ol_sd_read(&file, buf, OL_SD_BUF, &test->io);
			for (unsigned int i = 0; !ret && i < OL_SD_BUF; i += 4) {
				rand ^= rand << 13;
				rand ^= rand >> 17;
				rand ^= rand << 5;
				if (!pass) sys_put_le32(rand, buf + i);
				else if (sys_get_le32(buf + i) != rand) ret = -EBADMSG;
			}
			if (ret) break;
			crc = crc32_ieee_update(crc, buf, OL_SD_BUF);
			if (pass) continue;
			ret = ol_sd_write(&file, buf, OL_SD_BUF, &test->io);
			if (!ret && ((pos + OL_SD_BUF) % OL_SD_BATCH == 0 ||
				     pos + OL_SD_BUF == test->size)) {
				ret = ol_sd_sync(&file, &test->io);
			}
		}
		if (!ret && fs_tell(&file) != (off_t)test->size) ret = -EMSGSIZE;
		int close_rc = fs_close(&file);
		if (!ret) ret = close_rc;
		if (!pass) expected = crc;
		else if (!ret && crc != expected) ret = -EBADMSG;
		else if (!ret) test->crc = crc;
	}
	int removed = fs_unlink(path);
	return removed ? removed : ret;
}
