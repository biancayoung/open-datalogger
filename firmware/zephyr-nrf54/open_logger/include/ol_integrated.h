/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "ol_sd_io.h"

void ol_vision_init(void);
int ol_vision_command(const uint8_t *data, size_t len, uint8_t *out, bool ble);
int ol_photo_read(const uint8_t *data, size_t len, uint8_t *out, size_t capacity, bool ble);
struct ol_vision_sample;
struct sscma_classes_result;
bool ol_vision_count(uint32_t *events, struct ol_vision_sample *sample);
bool ol_vision_classification(struct sscma_classes_result *result, uint32_t *sequence,
			      uint32_t *age_ms);
void ol_vision_ble_disconnected(void);

int ol_storage_save_photo(const uint8_t *jpeg, size_t size, char name[13]);
int ol_storage_sync_begin(void);
void ol_storage_sync_end(void);

void ol_sync_init(void);
int ol_sd_command(const uint8_t *data, size_t len, uint8_t *out);
uint8_t *ol_transfer_scratch(void);
int ol_sync_timing(uint8_t *out, uint8_t version);
struct ol_burst_stats {
	uint32_t requests, wide, mixed, missing, head, tail, empty;
	uint32_t first_ms, radio_ms, sd_wait_ms;
	struct ol_sd_stats io;
};
void ol_sync_burst_stats(const struct ol_burst_stats *stats);
bool ol_sync_raw_test(void);
bool ol_sync_stream_crc(void);
void ol_sync_encoded(uint32_t original, uint32_t encoded);
uint32_t ol_sync_age(void);
void ol_sync_peer_age(uint32_t elapsed);
void ol_sync_inventory(uint32_t bytes);
void ol_sync_finishing(void);
void ol_sync_uncoded(void);
void ol_sync_window(uint8_t slots);
size_t ol_sync_diagnostic(char *out, size_t capacity);
int ol_sync_command(const uint8_t *data, size_t len, uint8_t *out);
bool ol_sync_active(void);
bool ol_sync_cancelled(void);
int ol_transfer_run(bool source);
int ol_sync_min_rssi(void);
void ol_sync_rssi(int average, int spread);
void ol_sync_packet(bool sent);
void ol_sync_link(uint8_t rate, uint8_t reason);
void ol_sync_repair(void);
void ol_sync_quality(int rssi);
void ol_sync_payload(uint32_t bytes, uint32_t ms);
uint8_t ol_sync_cap(void);
bool ol_sync_benchmark(void);
enum ol_delta_stage { DELTA_IDLE, DELTA_COMPARE, DELTA_RECEIVE, DELTA_VERIFY, DELTA_PUBLISH };
void ol_sync_delta(uint8_t stage, uint32_t checkpoint, uint32_t reused,
		   uint32_t resumed, uint32_t blocks, uint32_t repairs, uint32_t overlaps);
void ol_sync_file(const char *path, uint32_t size, uint32_t offset);
void ol_sync_counts(uint32_t total, uint32_t copied, uint32_t skipped, uint32_t bytes);
void ol_sync_phase(uint8_t phase, int error);

enum ol_sync_phase {
	OL_SYNC_IDLE, OL_SYNC_WAIT, OL_SYNC_CONNECT, OL_SYNC_CHECK, OL_SYNC_LIST,
	OL_SYNC_COPY, OL_SYNC_COMPLETE, OL_SYNC_FAILED, OL_SYNC_STOPPED, OL_SYNC_STOPPING,
};
