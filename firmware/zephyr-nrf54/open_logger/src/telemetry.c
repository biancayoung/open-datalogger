/* SPDX-License-Identifier: Apache-2.0 */
#include "ol_imu_units.h"
#include "ol_services.h"
#include "audio_event.h"

#include <math.h>
#include <string.h>
#include <zephyr/audio/dmic.h>
#include <zephyr/device.h>
#include <zephyr/drivers/regulator.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>

LOG_MODULE_REGISTER(ol_telemetry, LOG_LEVEL_INF);

/* PDM 16 kHz mono: one block is 1600 samples = 100 ms; RMS/peak span that block. */
#define MIC_RATE 16000
#define MIC_BLOCK_BYTES (MIC_RATE / 10 * 2)
#define MIC_BLOCKS 8

static K_THREAD_STACK_DEFINE(telemetry_stack, 4096);
K_MEM_SLAB_DEFINE_STATIC(mic_slab, MIC_BLOCK_BYTES, MIC_BLOCKS, 4);
static const struct device *imu = DEVICE_DT_GET(DT_ALIAS(imu0));
static const struct device *bus = DEVICE_DT_GET(DT_NODELABEL(i2c30));
static const struct device *supply = DEVICE_DT_GET(DT_NODELABEL(imu_vdd));
static const struct device *dmic = DEVICE_DT_GET(DT_ALIAS(dmic0));
static struct ol_telemetry state;
static struct ol_audio_event audio_events;
static struct ol_audio_hpf audio_hpf;
static K_MUTEX_DEFINE(state_lock);
static K_MUTEX_DEFINE(hw_lock);
static atomic_t paused;
static atomic_t pause_reasons;
static atomic_t stop;
static bool imu_ready;
static bool mic_ready;
static atomic_t mic_running;
static uint32_t next_imu_ms;
static struct k_thread telemetry_thread;

int ol_telemetry_hw_lock(k_timeout_t timeout)
{
	return k_mutex_lock(&hw_lock, timeout);
}

void ol_telemetry_hw_unlock(void)
{
	k_mutex_unlock(&hw_lock);
}

void ol_telemetry_quiesce(void)
{
	ol_telemetry_pause_reason(OL_TELEMETRY_PAUSE_DIAG, true);
	if (ol_telemetry_hw_lock(K_MSEC(2000))) {
		return;
	}
	if (atomic_get(&mic_running)) {
		(void)dmic_trigger(dmic, DMIC_TRIGGER_STOP);
		atomic_set(&mic_running, 0);
	}
	ol_telemetry_hw_unlock();
}

static void capture_imu(void)
{
	struct sensor_value a[3], g[3];
	struct ol_telemetry next;
	int ret;

	if (!imu_ready) {
		return;
	}
	/* Diagnostics takes the same lock across its raw I2C and sensor calls. */
	if (ol_telemetry_hw_lock(K_MSEC(200))) {
		return;
	}
	ret = sensor_sample_fetch(imu);
	if (!ret) {
		ret = sensor_channel_get(imu, SENSOR_CHAN_ACCEL_XYZ, a);
	}
	if (!ret) {
		ret = sensor_channel_get(imu, SENSOR_CHAN_GYRO_XYZ, g);
	}
	ol_telemetry_hw_unlock();
	k_mutex_lock(&state_lock, K_FOREVER);
	next = state;
	next.sequence++;
	if (ret) {
		next.imu_error = MIN(-ret, 255);
	} else {
		for (int i = 0; i < 3; ++i) {
			/* Sensor API delivers SI units; telemetry is mg / milli-degree/s. */
			next.accel_mg[i] = ol_imu_si_to_mg(&a[i]);
			next.gyro_mdps[i] = ol_imu_si_to_mdps(&g[i]);
		}
		next.imu_age_ms = 0;
		next.imu_error = 0;
	}
	state = next;
	k_mutex_unlock(&state_lock);
}

static void start_mic(void)
{
	struct pcm_stream_cfg stream = {
		.pcm_rate = MIC_RATE, .pcm_width = 16,
		.block_size = MIC_BLOCK_BYTES, .mem_slab = &mic_slab,
	};
	struct dmic_cfg cfg = {
		.io = {
			.min_pdm_clk_freq = 1000000, .max_pdm_clk_freq = 3500000,
			.min_pdm_clk_dc = 40, .max_pdm_clk_dc = 60,
		},
		.streams = &stream,
		.channel = {
			.req_num_streams = 1, .req_num_chan = 1,
			.req_chan_map_lo = dmic_build_channel_map(0, 0, PDM_CHAN_LEFT),
		},
	};
	int ret;

	if (!mic_ready) {
		return;
	}
	if (ol_telemetry_hw_lock(K_MSEC(200))) {
		return;
	}
	ret = dmic_configure(dmic, &cfg);
	if (!ret) {
		ol_audio_hpf_reset(&audio_hpf);
		ret = dmic_trigger(dmic, DMIC_TRIGGER_START);
	}
	ol_telemetry_hw_unlock();
	atomic_set(&mic_running, ret == 0);
	if (ret) {
		k_mutex_lock(&state_lock, K_FOREVER);
		state.mic_error = MIN(-ret, 255);
		k_mutex_unlock(&state_lock);
		/* Rate-limited: status is also queryable via the mic_error state field. */
		LOG_WRN_RATELIMIT_RATE(10000, "MIC start failed: %d", ret);
	}
}

static void capture_mic(void)
{
	void *buffer = NULL;
	size_t size = 0;
	int ret;

	if (ol_telemetry_hw_lock(K_MSEC(200))) {
		return;
	}
	ret = dmic_read(dmic, 0, &buffer, &size, 1000);
	if (ret) {
		ol_telemetry_hw_unlock();
		k_mutex_lock(&state_lock, K_FOREVER);
		state.sequence++;
		state.mic_error = MIN(-ret, 255);
		k_mutex_unlock(&state_lock);
		LOG_WRN_RATELIMIT_RATE(10000, "MIC read failed: %d", ret);
		return;
	}
	if (size < 2 || (size & 1)) {
		k_mem_slab_free(&mic_slab, buffer);
		ol_telemetry_hw_unlock();
		k_mutex_lock(&state_lock, K_FOREVER);
		state.sequence++;
		state.mic_error = MIN(EIO, 255);
		k_mutex_unlock(&state_lock);
		LOG_WRN_RATELIMIT_RATE(10000, "MIC bad block size: %u", size);
		return;
	}
	const int16_t *samples = buffer;
	uint16_t peak = 0;
	uint32_t rms = 0;

	if (IS_ENABLED(CONFIG_OPEN_LOGGER_AUDIO_HPF)) {
		rms = ol_audio_hpf_rms_peak(&audio_hpf, samples, size / 2, &peak);
	} else {
		uint64_t squares = 0;

		for (size_t i = 0; i < size / 2; ++i) {
			int32_t sample = samples[i];
			uint32_t magnitude = sample < 0 ? (uint32_t)-sample : (uint32_t)sample;

			peak = MAX(peak, MIN(magnitude, UINT16_MAX));
			squares += (uint64_t)(sample * sample);
		}
		rms = (uint32_t)sqrt((double)squares / (size / 2));
	}
	k_mem_slab_free(&mic_slab, buffer);
	ol_telemetry_hw_unlock();
	bool started = ol_audio_event_update(&audio_events, rms, k_uptime_get_32());

	k_mutex_lock(&state_lock, K_FOREVER);
	state.sequence++;
	state.mic_rms = MIN(rms, UINT16_MAX);
	state.mic_peak = peak;
	state.mic_age_ms = 0;
	state.mic_error = 0;
	state.sound_events = audio_events.events;
	state.sound_active = audio_events.active;
	if (started) {
		state.sound_event_age_ms = 0;
	}
	k_mutex_unlock(&state_lock);
}

static void telemetry_worker(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	uint32_t prev_ms = k_uptime_get_32();

	for (;;) {
		uint32_t now = k_uptime_get_32();
		bool pause = atomic_get(&paused) || atomic_get(&stop);

		if (pause && atomic_get(&mic_running)) {
			if (!ol_telemetry_hw_lock(K_MSEC(1000))) {
				(void)dmic_trigger(dmic, DMIC_TRIGGER_STOP);
				atomic_set(&mic_running, 0);
				ol_telemetry_hw_unlock();
			}
		}
		if (!pause && (int32_t)(now - next_imu_ms) >= 0) {
			capture_imu();
			next_imu_ms = now + 100;
		}
		if (!pause && !atomic_get(&mic_running)) {
			start_mic();
			k_msleep(20);
		} else if (!pause) {
			capture_mic();
		} else {
			k_msleep(20);
		}
		uint32_t after_ms = k_uptime_get_32();
		uint32_t elapsed = after_ms - prev_ms;

		prev_ms = after_ms;
		k_mutex_lock(&state_lock, K_FOREVER);
		if (state.imu_age_ms != UINT32_MAX) {
			state.imu_age_ms = state.imu_age_ms > (UINT32_MAX - 1u - elapsed) ?
				UINT32_MAX - 1u : state.imu_age_ms + elapsed;
		}
		if (state.mic_age_ms != UINT32_MAX) {
			state.mic_age_ms = state.mic_age_ms > (UINT32_MAX - 1u - elapsed) ?
				UINT32_MAX - 1u : state.mic_age_ms + elapsed;
		}
		if (state.sound_event_age_ms != UINT32_MAX) {
			state.sound_event_age_ms =
				state.sound_event_age_ms > (UINT32_MAX - 1u - elapsed) ?
				UINT32_MAX - 1u : state.sound_event_age_ms + elapsed;
		}
		if (pause) {
			state.sound_active = false;
		}
		k_mutex_unlock(&state_lock);
	}
}

void ol_telemetry_init(void)
{
	state.imu_age_ms = UINT32_MAX;
	state.mic_age_ms = UINT32_MAX;
	state.sound_event_age_ms = UINT32_MAX;
	ol_audio_event_reset(&audio_events);
	ol_audio_hpf_reset(&audio_hpf);
	if (device_is_ready(bus) && device_is_ready(imu) && device_is_ready(supply)) {
		struct sensor_value odr = {.val1 = 104, .val2 = 0};
		int ret = regulator_is_enabled(supply) ? 0 : regulator_enable(supply);

		if (!ret) {
			k_msleep(10);
			ret = sensor_attr_set(imu, SENSOR_CHAN_ACCEL_XYZ,
					      SENSOR_ATTR_SAMPLING_FREQUENCY, &odr);
		}
		if (!ret) {
			ret = sensor_attr_set(imu, SENSOR_CHAN_GYRO_XYZ,
					      SENSOR_ATTR_SAMPLING_FREQUENCY, &odr);
		}
		imu_ready = ret == 0;
		state.imu_error = ret ? MIN(-ret, 255) : 0;
	} else {
		state.imu_error = ENODEV;
	}
	mic_ready = device_is_ready(dmic);
	state.mic_error = mic_ready ? 0 : ENODEV;
}

void ol_telemetry_start(void)
{
	k_thread_create(&telemetry_thread, telemetry_stack, K_THREAD_STACK_SIZEOF(telemetry_stack),
			telemetry_worker, NULL, NULL, NULL, K_PRIO_PREEMPT(7), 0, K_NO_WAIT);
	k_thread_name_set(&telemetry_thread, "ol_telemetry");
}

void ol_telemetry_pause_reason(uint32_t reason, bool pause)
{
	if (pause) {
		atomic_or(&pause_reasons, reason);
	} else {
		atomic_and(&pause_reasons, ~reason);
	}
	atomic_set(&paused, atomic_get(&pause_reasons) != 0);
}

void ol_telemetry_snapshot(struct ol_telemetry *out)
{
	k_mutex_lock(&state_lock, K_FOREVER);
	*out = state;
	k_mutex_unlock(&state_lock);
}

int ol_telemetry_serialize(uint8_t *out, size_t capacity, bool sd_mounted)
{
	if (capacity < OL_TELEMETRY_SIZE) {
		return -ENOSPC;
	}
	memset(out, 0, OL_TELEMETRY_SIZE);
	k_mutex_lock(&state_lock, K_FOREVER);
	out[0] = OL_TELEMETRY_VERSION;
	out[1] = (state.imu_error == 0 && state.imu_age_ms < OL_TELEMETRY_STALE_MS ? OL_TELEMETRY_IMU_VALID : 0) |
		(state.mic_error == 0 && state.mic_age_ms < OL_TELEMETRY_STALE_MS ? OL_TELEMETRY_MIC_VALID : 0) |
		(atomic_get(&paused) || atomic_get(&stop) ? OL_TELEMETRY_PAUSED : 0) |
		(sd_mounted ? OL_TELEMETRY_SD_MOUNTED : 0) |
		(state.sound_active ? OL_TELEMETRY_SOUND_ACTIVE : 0);
	out[2] = state.imu_error;
	out[3] = state.mic_error;
	sys_put_le32(state.sequence, out + 4);
	sys_put_le32(state.imu_age_ms, out + 8);
	sys_put_le32(state.mic_age_ms, out + 12);
	for (int i = 0; i < 3; ++i) {
		sys_put_le32((uint32_t)state.accel_mg[i], out + 16 + i * 4);
		sys_put_le32((uint32_t)state.gyro_mdps[i], out + 28 + i * 4);
	}
	sys_put_le16(state.mic_rms, out + 40);
	sys_put_le16(state.mic_peak, out + 42);
	sys_put_le32(k_uptime_get_32(), out + 44);
	sys_put_le32(state.sound_events, out + 48);
	k_mutex_unlock(&state_lock);
	return OL_TELEMETRY_SIZE;
}
