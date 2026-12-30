/* SPDX-License-Identifier: Apache-2.0 */
#ifndef OPEN_LOGGER_TELEMETRY_H
#define OPEN_LOGGER_TELEMETRY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <zephyr/kernel.h>

#define OL_TELEMETRY_SIZE 52
#define OL_TELEMETRY_VERSION 1u
#define OL_TELEMETRY_IMU_VALID (1u << 0)
#define OL_TELEMETRY_MIC_VALID (1u << 1)
#define OL_TELEMETRY_PAUSED (1u << 2)
#define OL_TELEMETRY_SD_MOUNTED (1u << 3)
#define OL_TELEMETRY_SOUND_ACTIVE (1u << 4)
/* Samples older than this are not "live": the valid bits and the CSV IMU/MIC
 * cells must clear after a pause instead of replaying stale values forever.
 */
#define OL_TELEMETRY_STALE_MS 5000u

enum ol_telemetry_pause_reason {
	OL_TELEMETRY_PAUSE_POWER = (1u << 0),
	OL_TELEMETRY_PAUSE_DIAG = (1u << 1),
};

struct ol_telemetry {
	uint32_t sequence;
	uint32_t imu_age_ms;
	uint32_t mic_age_ms;
	int32_t accel_mg[3];
	int32_t gyro_mdps[3];
	uint16_t mic_rms;
	uint16_t mic_peak;
	uint32_t sound_events;
	uint32_t sound_event_age_ms;
	bool sound_active;
	uint8_t imu_error;
	uint8_t mic_error;
};

void ol_telemetry_init(void);
void ol_telemetry_start(void);
void ol_telemetry_pause_reason(uint32_t reason, bool paused);
/* Copies the latest IMU/MIC state; safe from any context for CSV snapshotting. */
void ol_telemetry_snapshot(struct ol_telemetry *out);
/* Serializes IMU/MIC access between the live capture thread and diagnostics. */
int ol_telemetry_hw_lock(k_timeout_t timeout);
void ol_telemetry_hw_unlock(void);
/* Pauses live capture and waits for the current IMU/MIC operation to finish. */
void ol_telemetry_quiesce(void);
int ol_telemetry_serialize(uint8_t *out, size_t capacity, bool sd_mounted);

#endif
