/* SPDX-License-Identifier: Apache-2.0 */
#include "ol_time.h"

#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <errno.h>

static K_MUTEX_DEFINE(time_lock);
static uint32_t current_boot_id = 1u;
static bool clock_synced;
static uint64_t base_utc_s;
static uint32_t synced_uptime_ms;
static int16_t tz_offset_min;
static uint32_t clock_uncertainty_ms = 500u;

void ol_time_init_boot_id(uint32_t boot_id)
{
	k_mutex_lock(&time_lock, K_FOREVER);
	current_boot_id = boot_id ? boot_id : 1u;
	k_mutex_unlock(&time_lock);
}

uint32_t ol_time_boot_id(void)
{
	uint32_t id;

	k_mutex_lock(&time_lock, K_FOREVER);
	id = current_boot_id;
	k_mutex_unlock(&time_lock);
	return id;
}

void ol_time_snapshot(uint32_t now_ms, uint64_t *utc_epoch_s, bool *synced,
		      uint32_t *boot_id, uint32_t *uncertainty_ms)
{
	k_mutex_lock(&time_lock, K_FOREVER);
	if (synced) {
		*synced = clock_synced;
	}
	if (boot_id) {
		*boot_id = current_boot_id;
	}
	if (utc_epoch_s) {
		if (clock_synced) {
			uint32_t elapsed_ms = now_ms - synced_uptime_ms;

			*utc_epoch_s = base_utc_s + (uint64_t)(elapsed_ms / 1000u);
		} else {
			*utc_epoch_s = 0u;
		}
	}
	if (uncertainty_ms) {
		*uncertainty_ms = clock_synced ? clock_uncertainty_ms : 0u;
	}
	k_mutex_unlock(&time_lock);
}

int ol_time_command(const uint8_t *request, size_t request_length,
		    uint8_t *out, size_t capacity)
{
	if (capacity < OLP_TIME_STATE_SIZE) {
		return -ENOSPC;
	}
	if (request_length != 0u && request_length != 10u) {
		return -EINVAL;
	}

	uint32_t now_ms = k_uptime_get_32();

	k_mutex_lock(&time_lock, K_FOREVER);
	if (request_length == 10u) {
		uint64_t epoch_s = sys_get_le64(request);
		int16_t tz_min = (int16_t)sys_get_le16(request + 8);

		if (epoch_s < 1700000000ULL || tz_min < -720 || tz_min > 840) {
			k_mutex_unlock(&time_lock);
			return -EINVAL;
		}
		base_utc_s = epoch_s;
		tz_offset_min = tz_min;
		synced_uptime_ms = now_ms;
		clock_synced = true;
		clock_uncertainty_ms = 500u;
	}

	uint64_t utc_now = clock_synced
		? base_utc_s + (uint64_t)((now_ms - synced_uptime_ms) / 1000u)
		: 0u;

	out[0] = 1u;
	out[1] = clock_synced ? 0x01u : 0x00u;
	sys_put_le16((uint16_t)tz_offset_min, out + 2);
	sys_put_le32(current_boot_id, out + 4);
	sys_put_le64(utc_now, out + 8);
	sys_put_le32(clock_synced ? clock_uncertainty_ms : 0u, out + 16);
	k_mutex_unlock(&time_lock);
	return (int)OLP_TIME_STATE_SIZE;
}
