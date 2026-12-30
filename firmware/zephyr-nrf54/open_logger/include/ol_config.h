/* SPDX-License-Identifier: Apache-2.0 */
#ifndef OPEN_LOGGER_CONFIG_H
#define OPEN_LOGGER_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OL_NAME_MAX 24
#define OL_APP_VERSION "0.12.1"
#define OL_APP_CODE "OPEN_LOGGER_INTEGRATED"
/* CONFIG symbols are available in every translation unit via autoconf.h. */
#if defined(CONFIG_OPEN_LOGGER_DIAGNOSTICS)
#define OL_APP_FEATURES "BLE+OLP_UART+LIVE(IMU,MIC)+SHT4x+SD+VISION+LORA_FLRC_DELTA+AUDIO_EVENTS+BOOT_CHECK"
#else
#define OL_APP_FEATURES "BLE+OLP_UART+LIVE(IMU,MIC)+SHT4x+SD+VISION+LORA_FLRC_DELTA+AUDIO_EVENTS"
#endif

struct ol_config {
	char name[OL_NAME_MAX];
	uint32_t sample_period_ms;
	uint32_t live_period_ms;
	bool logging;
	bool demo;
};

struct ol_sample {
	uint32_t sequence;
	int64_t uptime_ms;
	uint32_t available;
	int32_t temperature_centi_c;
	uint32_t humidity_centi_percent;
	int32_t pressure_pa;
	uint32_t vision_events;
	uint32_t sound_events;
	uint16_t battery_mv;
	uint8_t battery_percent;
};

enum ol_sensor {
	OL_SENSOR_ENVIRONMENT = (1u << 0),
	OL_SENSOR_VISION = (1u << 1),
	OL_SENSOR_SOUND = (1u << 2),
};

/* CSV v2 validity bitmap. The OLP `available` field is unchanged on the wire;
 * these bits only decide which CSV columns carry data, invalid ones stay empty.
 */
enum ol_log_valid {
	OL_LOG_ENV = (1u << 0),
	OL_LOG_IMU = (1u << 1),
	OL_LOG_MIC = (1u << 2),
	OL_LOG_BATTERY_MV = (1u << 3),
	OL_LOG_CHARGE = (1u << 4),
};

/* Unified record for DATA/ENV.CSV (see docs/). Built once per sample period
 * from the environment sample, the live telemetry snapshot and the control
 * battery facts so one row is one snapshot in time.
 */
struct ol_vision_sample {
	int8_t stable, raw;
	uint8_t mask, score;
};

struct ol_log_record {
	struct ol_vision_sample vision;
	struct ol_sample sample;
	uint16_t log_valid;
	int32_t accel_mg[3];
	int32_t gyro_mdps[3];
	uint16_t mic_rms;
	uint16_t mic_peak;
	uint8_t imu_error;
	uint8_t mic_error;
	uint8_t env_error;
	uint8_t charge_state;
};

void ol_config_init(struct ol_config *config);
int ol_config_validate(const struct ol_config *config);
int ol_config_serialize(const struct ol_config *config, uint8_t *out,
			size_t capacity);
int ol_config_deserialize(struct ol_config *config, const uint8_t *data,
			  size_t length);
void ol_sensors_init(void);
void ol_sensors_sample(const struct ol_config *config, struct ol_sample *sample);
int ol_sensors_serialize(const struct ol_sample *sample, uint8_t *out,
			 size_t capacity);
/* Human-readable environment sensor identity for the INFO text. */
const char *ol_sensors_name(void);
/* Last fetch error code (0 on the most recent success). */
int ol_sensors_last_error(void);

#endif
