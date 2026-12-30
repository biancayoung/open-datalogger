/* SPDX-License-Identifier: Apache-2.0 */
#include "ol_config.h"
#include "ol_control.h"
#include "olp.h"

#include <string.h>
#include <errno.h>
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/util.h>

LOG_MODULE_REGISTER(ol_sensors, LOG_LEVEL_INF);

#define ENV_RAW_DEVICE_FAILURES 3

void ol_config_init(struct ol_config *config)
{
	memset(config, 0, sizeof(*config));
	strcpy(config->name, "Field Node 01");
	config->sample_period_ms = 1000;
	config->live_period_ms = 500;
	config->logging = true;
}

int ol_config_validate(const struct ol_config *config)
{
	size_t length = strnlen(config->name, OL_NAME_MAX);

	if (length == 0 || length >= OL_NAME_MAX ||
	    config->sample_period_ms < 1000 || config->sample_period_ms > 86400000 ||
	    config->live_period_ms < 250 || config->live_period_ms > 60000) {
		return -EINVAL;
	}
	for (size_t i = 0; i < length; i++) {
		if ((uint8_t)config->name[i] < 0x20 || config->name[i] == 0x7f) {
			return -EINVAL;
		}
	}
	return 0;
}

int ol_config_serialize(const struct ol_config *config, uint8_t *out,
			size_t capacity)
{
	size_t length = strnlen(config->name, OL_NAME_MAX);

	if (capacity < 10 + length) {
		return -ENOSPC;
	}
	out[0] = length;
	olp_put_le32(out + 1, config->sample_period_ms);
	olp_put_le32(out + 5, config->live_period_ms);
	out[9] = (config->logging ? 1 : 0) | (config->demo ? 2 : 0);
	memcpy(out + 10, config->name, length);
	return 10 + length;
}

int ol_config_deserialize(struct ol_config *config, const uint8_t *data,
			  size_t length)
{
	struct ol_config next = *config;
	size_t name_length;

	if (length < 10) {
		return -EINVAL;
	}
	name_length = data[0];
	if (name_length >= OL_NAME_MAX || 10 + name_length != length) {
		return -EINVAL;
	}
	memcpy(next.name, data + 10, name_length);
	next.name[name_length] = '\0';
	next.sample_period_ms = olp_get_le32(data + 1);
	next.live_period_ms = olp_get_le32(data + 5);
	if ((data[9] & ~0x03) != 0) {
		return -EINVAL;
	}
	next.logging = (data[9] & 1) != 0;
	next.demo = (data[9] & 2) != 0;
	return ol_config_validate(&next) == 0 ? (*config = next, 0) : -EINVAL;
}

static bool environment_ready;
static bool environment_raw;
static int environment_error;
static unsigned int environment_device_failures;

/*
 * Raw SHT4x protocol fallback, field-proven on this carrier by grove_i2c_test
 * (measure 0xFD, 10 ms wait, 6-byte read, CRC8 poly 0x31 seed 0xff).
 * The Zephyr sht4x driver initializes once at boot with a soft reset on the
 * bus: a module that is absent or unpowered at that moment stays not-ready
 * for the whole boot and has no re-init API. Sampling a raw measurement on
 * every sample period instead gives hot-plug recovery without special state:
 * a failed write/read simply reports no data, the next period retries.
 */
static int environment_read_raw(int32_t *temperature_milli_c,
				uint32_t *humidity_milli_rh)
{
	static const uint8_t measure_command = 0xFD; /* high repeatability */
	const struct i2c_dt_spec sensor = I2C_DT_SPEC_GET(DT_NODELABEL(grove_sht4x));
	uint8_t data[6];
	uint16_t raw_temperature;
	uint16_t raw_humidity;
	int ret;

	if (!i2c_is_ready_dt(&sensor)) {
		return -ENODEV;
	}
	ret = i2c_write_dt(&sensor, &measure_command, sizeof(measure_command));
	if (ret) {
		return ret;
	}
	k_msleep(10);
	ret = i2c_read_dt(&sensor, data, sizeof(data));
	if (ret) {
		return ret;
	}
	if (crc8(data, 2, 0x31, 0xff, false) != data[2] ||
	    crc8(data + 3, 2, 0x31, 0xff, false) != data[5]) {
		return -EBADMSG;
	}
	raw_temperature = ((uint16_t)data[0] << 8) | data[1];
	raw_humidity = ((uint16_t)data[3] << 8) | data[4];
	*temperature_milli_c = -45000 +
		(int32_t)(((int64_t)raw_temperature * 175000) / 65535);
	*humidity_milli_rh = (uint32_t)(-6000 +
		(int32_t)(((uint32_t)raw_humidity * 125000) / 65535));
	return 0;
}

void ol_sensors_init(void)
{
#if DT_HAS_COMPAT_STATUS_OKAY(sensirion_sht3xd)
	const struct device *environment = DEVICE_DT_GET_ANY(sensirion_sht3xd);
	environment_ready = device_is_ready(environment);
#elif DT_HAS_COMPAT_STATUS_OKAY(sensirion_sht4x)
	const struct device *environment = DEVICE_DT_GET_ANY(sensirion_sht4x);
	environment_ready = device_is_ready(environment);
#endif
	/* A module absent at boot fails the driver init (soft reset NACKs);
	 * sampling then falls back to the raw protocol until it answers.
	 */
	LOG_INF("Environment sensor %s: %s", ol_sensors_name(),
		environment_ready ? "ready" :
		"absent at boot; raw SHT4x probe armed");
}

const char *ol_sensors_name(void)
{
#if DT_HAS_COMPAT_STATUS_OKAY(sensirion_sht3xd)
	return "Grove SHT3x @J5";
#elif DT_HAS_COMPAT_STATUS_OKAY(sensirion_sht4x)
	return "Grove SHT4x @J5";
#else
	return "none";
#endif
}

int ol_sensors_last_error(void)
{
	/* Positive errno, 0 on the most recent success. ENODEV only until the
	 * raw path has also never answered (module genuinely absent).
	 */
	if (!environment_ready && !environment_raw) {
		return ENODEV;
	}
	return environment_error;
}

void ol_sensors_sample(const struct ol_config *config, struct ol_sample *sample)
{
	static uint32_t sequence;

	memset(sample, 0, sizeof(*sample));
	sample->sequence = sequence++;
	sample->uptime_ms = k_uptime_get();
	if (!config->demo && ol_control_grove_acquire(OL_GROVE_VOLTAGE_3V3)) {
		int32_t temperature_milli_c = 0;
		uint32_t humidity_milli_rh = 0;
		int ret = -ENODEV;

		if (environment_ready && !environment_raw) {
#if DT_HAS_COMPAT_STATUS_OKAY(sensirion_sht3xd) || DT_HAS_COMPAT_STATUS_OKAY(sensirion_sht4x)
#if DT_HAS_COMPAT_STATUS_OKAY(sensirion_sht3xd)
			const struct device *environment = DEVICE_DT_GET_ANY(sensirion_sht3xd);
#elif DT_HAS_COMPAT_STATUS_OKAY(sensirion_sht4x)
			const struct device *environment = DEVICE_DT_GET_ANY(sensirion_sht4x);
#endif
			struct sensor_value temperature;
			struct sensor_value humidity;

			ret = sensor_sample_fetch(environment);
			if (!ret) {
				ret = sensor_channel_get(environment, SENSOR_CHAN_AMBIENT_TEMP, &temperature);
			}
			if (!ret) {
				ret = sensor_channel_get(environment, SENSOR_CHAN_HUMIDITY, &humidity);
			}
			if (!ret) {
				environment_device_failures = 0;
				sample->temperature_centi_c = temperature.val1 * 100 + temperature.val2 / 10000;
				sample->humidity_centi_percent = humidity.val1 * 100 + humidity.val2 / 10000;
				environment_error = 0;
				sample->available |= OL_SENSOR_ENVIRONMENT;
			} else {
				environment_error = MIN(-ret, 255);
				LOG_WRN_RATELIMIT_RATE(10000, "Environment device read failed: %d", ret);
				/* Repeated failures switch to the raw protocol so a hot-
				 * plugged module recovers instead of wedging this session.
				 */
				if (++environment_device_failures >= ENV_RAW_DEVICE_FAILURES) {
					environment_raw = true;
					LOG_WRN("Environment device path failing; switching to raw SHT4x");
				}
			}
#endif
		}
		if (!environment_ready || environment_raw) {
			ret = environment_read_raw(&temperature_milli_c, &humidity_milli_rh);
			if (!ret) {
				sample->temperature_centi_c = temperature_milli_c / 10;
				sample->humidity_centi_percent = humidity_milli_rh / 10;
				environment_error = 0;
				sample->available |= OL_SENSOR_ENVIRONMENT;
				if (!environment_raw) {
					environment_raw = true;
					LOG_INF("Environment sensor recovered via raw SHT4x path");
				}
			} else {
				environment_error = MIN(-ret, 255);
				LOG_WRN_RATELIMIT_RATE(10000, "Environment raw read failed: %d", ret);
			}
		}
		ol_control_grove_release();
	}
	if (config->demo) {
		int32_t phase = sample->sequence % 60;

		sample->available = OL_SENSOR_ENVIRONMENT;
		sample->temperature_centi_c = 2200 + phase * 5;
		sample->humidity_centi_percent = 5800 + phase * 10;
		sample->pressure_pa = 101325;
		sample->battery_mv = 3900;
		sample->battery_percent = 68;
		sample->vision_events = phase % 3;
		sample->sound_events = phase % 2;
	}
}

int ol_sensors_serialize(const struct ol_sample *sample, uint8_t *out,
			 size_t capacity)
{
	size_t offset = 0;

	if (capacity < 44) {
		return -ENOSPC;
	}
	out[offset++] = 0;
	out[offset++] = OLP_VERSION;
	out[offset++] = 0;
	out[offset++] = 0;
	/* Fixed-width fields; no native structure padding on the wire. */
	sys_put_le32(sample->sequence, out + offset);
	sys_put_le32((uint32_t)sample->uptime_ms, out + offset + 4);
	sys_put_le32((uint32_t)((uint64_t)sample->uptime_ms >> 32), out + offset + 8);
	sys_put_le32(sample->available, out + offset + 12);
	sys_put_le32((uint32_t)sample->temperature_centi_c, out + offset + 16);
	sys_put_le32(sample->humidity_centi_percent, out + offset + 20);
	sys_put_le32((uint32_t)sample->pressure_pa, out + offset + 24);
	sys_put_le32(sample->vision_events, out + offset + 28);
	sys_put_le32(sample->sound_events, out + offset + 32);
	sys_put_le16(sample->battery_mv, out + offset + 36);
	out[offset + 38] = sample->battery_percent;
	out[offset + 39] = 0;
	return offset + 40;
}
