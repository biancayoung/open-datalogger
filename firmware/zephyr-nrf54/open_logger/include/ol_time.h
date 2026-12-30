/* SPDX-License-Identifier: Apache-2.0 */
#ifndef OPEN_LOGGER_TIME_H
#define OPEN_LOGGER_TIME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OLP_TIME_STATE_SIZE 20u

void ol_time_init_boot_id(uint32_t boot_id);
uint32_t ol_time_boot_id(void);
int ol_time_command(const uint8_t *request, size_t request_length,
		    uint8_t *out, size_t capacity);
void ol_time_snapshot(uint32_t now_ms, uint64_t *utc_epoch_s, bool *synced,
		      uint32_t *boot_id, uint32_t *uncertainty_ms);

#endif
