/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <zephyr/fs/fs.h>
#include <stdint.h>
#include <stdbool.h>

#define OL_SD_BATCH (256u * 1024u)
#define OL_SD_BUF (16u * 1024u)

struct ol_sd_stats {
	uint32_t read_ms, write_ms, sync_ms, alloc_ms;
	uint32_t syncs, reserved, fallback;
	uint32_t read_bytes, written_bytes, cursor_ms;
};

struct ol_sd_test {
	uint32_t size, started, elapsed, crc;
	uint8_t phase, error;
	struct ol_sd_stats io;
};

enum ol_sd_phase {
	OL_SD_IDLE, OL_SD_PREPARE, OL_SD_WRITE, OL_SD_READ, OL_SD_DONE,
	OL_SD_FAILED, OL_SD_STOPPED,
};

int ol_sd_allocate(struct fs_file_t *file, uint32_t size, struct ol_sd_stats *stats);
int ol_sd_write(struct fs_file_t *file, const uint8_t *buf, size_t len, struct ol_sd_stats *stats);
int ol_sd_read(struct fs_file_t *file, uint8_t *buf, size_t len, struct ol_sd_stats *stats);
int ol_sd_sync(struct fs_file_t *file, struct ol_sd_stats *stats);
int ol_sd_bench_run(struct ol_sd_test *test, uint8_t *buf,
		    bool (*notify)(const struct ol_sd_test *test));
