/* SPDX-License-Identifier: Apache-2.0 */
#ifndef SD_CARD_H
#define SD_CARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SD_PATH_MAX 232
#ifdef CONFIG_OPEN_LOGGER_SYNC
#define SD_MIRROR_DIR CONFIG_OL_SYNC_DIR
#define SD_SITE_ID CONFIG_OL_SYNC_SITE
#else
#define SD_MIRROR_DIR CONFIG_BLE_SYNC_MIRROR_DIR
#define SD_SITE_ID CONFIG_BLE_SYNC_SITE_ID
#endif
#define SD_MIRROR_ROOT "/SD:/" SD_MIRROR_DIR
#define SD_META_DIR "_A_SYNC"
#define SD_MIRROR_META SD_MIRROR_ROOT "/" SD_META_DIR
#define SD_MANIFEST_REL "SYNC_META/MANIFEST.TXT"
#define SD_MANIFEST_DEST_REL SD_META_DIR "/A_MANIFEST.TXT"
#define SD_MANIFEST_LOCAL SD_MIRROR_META "/A_MANIFEST.TXT"
#define SD_STATE_PATH SD_MIRROR_META "/STATE.TXT"
#define SD_REPORT_PATH SD_MIRROR_META "/REPORT.TXT"

struct sd_sync_entry {
	char path[SD_PATH_MAX];
	uint32_t size;
	uint32_t crc;
};

struct sd_test_result {
	uint32_t bytes;
	uint32_t write_ms;
	uint32_t verify_ms;
	uint32_t total_kib;
	uint32_t free_kib;
};

/* Try to power and mount the card. Returns 0 when /SD: is usable. */
int sd_card_init(void);
/* Retry-aware wrapper; returns 0 when mounted, -EBUSY while backing off. */
int sd_card_poll(void);
bool sd_card_ready(void);
int sd_card_space(uint32_t *total_kib, uint32_t *free_kib);

/* Write a deterministic file, sync it, read it back and compare every byte. */
int sd_card_selftest(size_t bytes, struct sd_test_result *result);

/* Unit A: read one file. `name` is relative to /SD:/DATA. */
int sd_source_open(const char *name, uint32_t *size);
/* Unit A: read any file path relative to /SD:. */
int sd_source_open_path(const char *rel_path, uint32_t *size);
int sd_source_seek(uint32_t offset);
int sd_source_read(void *buffer, size_t length);
void sd_source_close(void);
/* Create an explicitly named test file only when it does not exist yet. */
int sd_source_create_demo(const char *name, uint32_t bytes);
/* Unit A: build SYNC_META/MANIFEST.TXT for every file below /SD:. */
int sd_manifest_create(uint32_t *total_bytes, uint32_t *file_count);

int sd_inventory_create(uint32_t *total_bytes, uint32_t *file_count);

/* Unit B: 1:1 mirror below /SD:/A_MIRROR, with .part + read-back verify. */
int sd_mirror_mkdir(const char *rel_path);
int sd_mirror_begin(const char *rel_path);
int sd_mirror_write(const void *buffer, size_t length);
int sd_mirror_finish(uint32_t expected_size, uint32_t expected_crc);
void sd_mirror_abort(void);
int sd_mirror_verify_file(const char *rel_path, uint32_t expected_size,
			  uint32_t expected_crc);

/* Unit B: completed-file state and sync report. */
int sd_state_load(struct sd_sync_entry *entries, size_t max, size_t *count);
int sd_state_save(const struct sd_sync_entry *entries, size_t count);
int sd_report_write(const char *text);

/* Flat temporary receiver retained for the old single-file demo. */
int sd_sink_begin(const char *source_name, char *final_name, size_t capacity);
int sd_sink_write(const void *buffer, size_t length);
int sd_sink_finish(uint32_t expected_size);
void sd_sink_abort(void);

#endif