/* SPDX-License-Identifier: Apache-2.0 */
#include "ol_config.h"
#include "ol_control.h"
#include "ol_diagnostics.h"
#include "ol_services.h"
#include "ol_integrated.h"
#include "ol_time.h"
#include "sscma_classes.h"

#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/reboot.h>
#include <string.h>

LOG_MODULE_REGISTER(open_logger, LOG_LEVEL_INF);

static struct ol_config configuration;
static K_MUTEX_DEFINE(config_mutex);
static struct ol_sample latest;
static uint32_t last_sample_ms;
static uint32_t last_live_ms;
static uint32_t next_storage_ms;
#define EVENT_QUEUE_CAP 8u

enum ol_event_stage {
	EV_IDLE = 0,
	EV_QUEUED = 1,
	EV_CAPTURING = 2,
};

struct ol_pending_event {
	uint32_t seq;
	uint32_t uptime_start_ms;
	uint32_t deadline_ms;
	uint32_t capture_before;
	uint32_t inference_sequence;
	struct sscma_classes_result classification;
	uint16_t rms_max;
	uint16_t peak_max;
	uint8_t stage;
	bool classification_valid;
};

static struct ol_pending_event event_queue[EVENT_QUEUE_CAP];
static uint8_t event_q_head;
static uint8_t event_q_count;
static uint32_t event_seq_counter;
static uint32_t event_queue_overflows;
#if !IS_ENABLED(CONFIG_OPEN_LOGGER_GROVE_EVENT_TRIGGER)
static uint32_t last_sound_event;
#endif
static uint32_t last_sound_capture_ms;
static bool has_sound_capture;
static K_MUTEX_DEFINE(sample_mutex);
#if IS_ENABLED(CONFIG_OPEN_LOGGER_GROVE_EVENT_TRIGGER)
static uint32_t last_grove_event_sequence;
#endif

static void queue_observation(uint32_t now, const struct ol_telemetry *audio,
			      const struct sscma_classes_result *classification,
			      uint32_t inference_sequence)
{
	if (event_q_count >= EVENT_QUEUE_CAP) {
		event_queue_overflows++;
		return;
	}
	uint8_t slot = (event_q_head + event_q_count) % EVENT_QUEUE_CAP;

	event_queue[slot] = (struct ol_pending_event){
		.seq = ++event_seq_counter,
		.uptime_start_ms = now,
		.deadline_ms = now + 2000u,
		.rms_max = audio->mic_rms,
		.peak_max = audio->mic_peak,
		.stage = EV_QUEUED,
	};
	if (classification) {
		event_queue[slot].classification = *classification;
		event_queue[slot].classification_valid = true;
		event_queue[slot].inference_sequence = inference_sequence;
	}
	event_q_count++;
}

static void publish_observation_manifest(const struct ol_pending_event *ev, uint32_t now_ms,
					 const char *capture_status, const char *img_name,
					 uint32_t img_bytes, uint32_t img_crc, int err_code)
{
	static char canonical[2048];
	static char final_json[2304];
	char event_id[28];
	char filename[36];
	uint64_t utc_s = 0;
	uint32_t boot_id = 1;
	uint32_t unc_ms = 0;
	bool synced = false;

	ol_time_snapshot(now_ms, &utc_s, &synced, &boot_id, &unc_ms);
	snprintk(event_id, sizeof(event_id), "STA01-BOOT%02u-%07u", boot_id, ev->seq);
	snprintk(filename, sizeof(filename), "%s.JSON", event_id);

	char utc_field[32];
	if (synced && utc_s > 0) {
		snprintk(utc_field, sizeof(utc_field), "\"%llu\"", (unsigned long long)utc_s);
	} else {
		strcpy(utc_field, "null");
	}
	char img_field[24];
	char crc_field[16];
	if (img_name && img_name[0]) {
		snprintk(img_field, sizeof(img_field), "\"%s\"", img_name);
		snprintk(crc_field, sizeof(crc_field), "\"%08x\"", img_crc);
	} else {
		strcpy(img_field, "null");
		strcpy(crc_field, "null");
	}

	char grove_config_fields[128] = "";
	char grove_model_fields[448] = "";
	char grove_prep_field[96] = "";
	char grove_species_fields[512] = "";
	char grove_vela_field[64] = "";
#if IS_ENABLED(CONFIG_OPEN_LOGGER_GROVE_EVENT_TRIGGER)
	if (ev->classification_valid) {
		char predictions[384] = "[";
		size_t offset = 1;

		for (size_t index = 0; index < ev->classification.count; index++) {
			int written = snprintk(predictions + offset, sizeof(predictions) - offset,
				"%s{\"class_id\":%u,\"confidence\":%u}", index ? "," : "",
				ev->classification.predictions[index].target,
				ev->classification.predictions[index].score);

			if (written < 0 || (size_t)written >= sizeof(predictions) - offset) {
				return;
			}
			offset += (size_t)written;
		}
		if (offset + 2 > sizeof(predictions)) {
			return;
		}
		predictions[offset++] = ']';
		predictions[offset] = '\0';
		snprintk(grove_config_fields, sizeof(grove_config_fields),
			"\"config_crc32\":null,\"config_version\":\"0.12.1-phase2-grove\",");
		int m_len = snprintk(grove_model_fields, sizeof(grove_model_fields),
			"\"inference_firmware_version\":\"species_pdm-eventloop-1\","
			"\"inference_processor\":\"grove_vision_ai_v2_hx6538_ethos_u55\","
			"\"inference_sequence\":%u,\"model_crc32\":null,"
			"\"model_format\":\"tflite-int8-vela\",\"model_version\":\"%s\",",
			ev->inference_sequence, CONFIG_OPEN_LOGGER_GROVE_MODEL_VERSION);

		if (m_len < 0 || (size_t)m_len >= sizeof(grove_model_fields)) {
			return;
		}
		snprintk(grove_prep_field, sizeof(grove_prep_field),
			"\"preprocessing_version\":\"pcen-32x32-stft512-hann400-v1\",");
		int s_len = snprintk(grove_species_fields, sizeof(grove_species_fields),
			"\"species_class_count\":%u,\"species_predictions\":%s,"
			"\"species_set_version\":\"%s\",",
			CONFIG_OPEN_LOGGER_GROVE_MODEL_CLASS_COUNT, predictions,
			CONFIG_OPEN_LOGGER_GROVE_MODEL_VERSION);

		if (s_len < 0 || (size_t)s_len >= sizeof(grove_species_fields)) {
			return;
		}
		snprintk(grove_vela_field, sizeof(grove_vela_field),
			",\"vela_compiler_version\":\"%s\"", CONFIG_OPEN_LOGGER_GROVE_VELA_VERSION);
	}
#endif

	uint32_t dur_ms = now_ms >= ev->uptime_start_ms ? (now_ms - ev->uptime_start_ms) : 0u;
	/* Keys in alphabetical order to match event_store.py canonical_manifest_bytes(). */
	int n = snprintk(
		canonical, sizeof(canonical),
		"{\"audio_actual_size_bytes\":0,\"audio_crc32\":null,\"audio_expected_size_bytes\":0,"
		"\"audio_filename\":null,\"audio_status\":\"not_captured\",\"boot_id\":%u,"
		"\"capture_status\":\"%s\",\"clock_source\":\"%s\",\"clock_sync_quality\":\"%s\","
		"\"clock_sync_status\":\"%s\",\"clock_uncertainty_ms\":%u,%s\"device_id\":\"STA01\","
		"\"dropped_audio_blocks\":0,\"duration_ms\":%u,\"error_code\":%d,\"event_id\":\"%s\","
		"\"firmware_version\":\"%s\",\"image_actual_size_bytes\":%u,\"image_crc32\":%s,"
		"\"image_expected_size_bytes\":%u,\"image_filename\":%s,%s\"peak_max\":%u,%s"
		"\"queue_overflow_count\":%u,\"rms_max\":%u,\"schema_version\":\"1.0.0\","
		"\"sequence\":%u,\"site_id\":\"shenzhen-9f-balcony\",%s\"uptime_end_ms\":%u,"
		"\"uptime_start_ms\":%u,\"utc_start\":%s%s}",
		boot_id, capture_status,
		synced ? "olp_utc" : "uptime_only",
		synced ? "synced_high" : "unsynchronized",
		synced ? "synced" : "unsynchronized",
		unc_ms, grove_config_fields, dur_ms, err_code, event_id, OL_APP_VERSION,
		img_bytes, crc_field, img_bytes, img_field, grove_model_fields,
		ev->peak_max, grove_prep_field, event_queue_overflows, ev->rms_max,
		ev->seq, grove_species_fields, now_ms, ev->uptime_start_ms, utc_field, grove_vela_field);
	if (n <= 0 || n >= (int)sizeof(canonical)) {
		return;
	}
	uint32_t mcrc = crc32_ieee((const uint8_t *)canonical, (size_t)n);
	/* Insert manifest_crc32 right before the closing brace. */
	canonical[n - 1] = '\0';
	int m = snprintk(final_json, sizeof(final_json), "%s,\"manifest_crc32\":\"%08x\"}\n",
			 canonical, mcrc);
	if (m > 0 && m < (int)sizeof(final_json)) {
		int rc = ol_storage_save_manifest(filename, (const uint8_t *)final_json, (size_t)m);

		if (rc) {
			LOG_WRN("Manifest save failed for %s: %d", filename, rc);
		}
	}
}

static int send_response(bool from_ble, uint8_t type, uint16_t sequence, const uint8_t *payload,
			  size_t length)
{
	if (from_ble) {
		return ol_ble_notify(type, sequence, payload, length);
	}
	return ol_serial_send(type, sequence, payload, length);
}

static int command_received(const struct olp_frame *request, bool from_ble)
{
	uint8_t payload[512];
	uint8_t response_type = OLP_ACK;
	int length = 0;
	int ret = 0;

	switch (request->type) {
	case OLP_PING:
		response_type = OLP_PONG;
		if (request->length) {
			if (request->length > sizeof(payload)) {
				ret = -EMSGSIZE;
				break;
			}
			memcpy(payload, request->payload, request->length);
			length = request->length;
		}
		break;
	case OLP_GET_INFO:
		response_type = OLP_INFO;
		length = olp_put_text((char *)payload, sizeof(payload), 0, "Open Datalogger\n");
		length = olp_put_text((char *)payload, sizeof(payload), length, OL_APP_VERSION "\n");
		length = olp_put_text((char *)payload, sizeof(payload), length, "Board: XIAO nRF54LM20A / carrier V1.0a\n");
		length = olp_put_text((char *)payload, sizeof(payload), length,
				      "Code: " OL_APP_CODE "\nFeatures: " OL_APP_FEATURES "\n");
		length = olp_put_text((char *)payload, sizeof(payload), length, "Sensor: ");
		length = olp_put_text((char *)payload, sizeof(payload), length, IS_ENABLED(CONFIG_OPEN_LOGGER_VISION_BOOT) ? "J5 Vision AI V2 / SHT4x" : ol_sensors_name());
		length = olp_put_text((char *)payload, sizeof(payload), length, "\nDemo mode: ");
		length = olp_put_text((char *)payload, sizeof(payload), length, configuration.demo ? "on\n" : "off\n");
		length = olp_put_text((char *)payload, sizeof(payload), length,
				      "Heartbeat: yellow, 250 ms on/off\n");
#if defined(CONFIG_OPEN_LOGGER_DIAGNOSTICS)
		length = olp_put_text((char *)payload, sizeof(payload), length,
				      ol_diagnostics_summary());
#endif
		if (!from_ble) {
			length += ol_sync_diagnostic((char *)payload + length, sizeof(payload) - length);
			length += ol_ble_status((char *)payload + length, sizeof(payload) - length);
		}
		break;
	case OLP_GET_CONFIG:
		response_type = OLP_CONFIG;
		k_mutex_lock(&config_mutex, K_FOREVER);
		ret = ol_config_serialize(&configuration, payload, sizeof(payload));
		k_mutex_unlock(&config_mutex);
		length = ret;
		break;
	case OLP_SET_CONFIG:
		k_mutex_lock(&config_mutex, K_FOREVER);
		ret = ol_config_deserialize(&configuration, request->payload, request->length);
		if (!ret) {
			length = ol_config_serialize(&configuration, payload, sizeof(payload));
		}
		k_mutex_unlock(&config_mutex);
		response_type = OLP_CONFIG;
		break;
	case OLP_GET_SAMPLE:
		response_type = OLP_SAMPLE;
		k_mutex_lock(&sample_mutex, K_FOREVER);
		ret = ol_sensors_serialize(&latest, payload, sizeof(payload));
		k_mutex_unlock(&sample_mutex);
		length = ret;
		break;
	case OLP_GET_CONTROL:
		response_type = OLP_CONTROL_STATE;
		ret = ol_control_snapshot(payload, sizeof(payload));
		length = ret;
		break;
	case OLP_SET_CONTROL:
		response_type = OLP_CONTROL_STATE;
		ret = ol_control_set(request->payload, request->length, payload, sizeof(payload));
		length = ret;
		break;
	case OLP_VISION:
		response_type = OLP_VISION_STATE;
		ret = ol_vision_command(request->payload, request->length, payload, from_ble);
		length = ret;
		break;
	case OLP_PHOTO:
		response_type = OLP_PHOTO_DATA;
		ret = ol_photo_read(request->payload, request->length, payload, sizeof(payload), from_ble);
		length = ret;
		break;
	case OLP_SD_BENCH:
		response_type = OLP_SD_RESULT;
		ret = ol_sd_command(request->payload, request->length, payload);
		length = ret;
		break;
	case OLP_SET_TIME:
		response_type = OLP_TIME_STATE;
		ret = ol_time_command(request->payload, request->length, payload, sizeof(payload));
		length = ret;
		break;
	case OLP_SYNC_TIME:
		response_type = OLP_SYNC_TIMING;
		if (request->length > 1 || (request->length &&
		    (request->payload[0] < 2 || request->payload[0] > 4))) {
			ret = -EINVAL;
		} else {
			ret = ol_sync_timing(payload, request->length ? request->payload[0] : 1);
		}
		length = ret;
		break;
	case OLP_SYNC:
		response_type = OLP_SYNC_STATE;
		ret = ol_sync_command(request->payload, request->length, payload);
		length = ret;
		break;
	case OLP_GET_TELEMETRY:
		response_type = OLP_TELEMETRY;
		ret = ol_telemetry_serialize(payload, sizeof(payload), ol_storage_mounted());
		length = ret;
		break;
	case OLP_GET_STORAGE:
		response_type = OLP_STORAGE_STATE;
		ret = ol_storage_status(payload, sizeof(payload));
		length = ret;
		break;
	case OLP_MIRROR_LIST:
	case OLP_LIST_FILES:
		if (from_ble) {
			ret = -ENOTSUP;
			break;
		}
		if (request->length != 0u && request->length != 2u) {
			ret = -EINVAL;
			break;
		}
		response_type = request->type == OLP_MIRROR_LIST ? OLP_MIRROR_FILES : OLP_FILE_LIST;
		{
			uint16_t skip = request->length == 2u ? sys_get_le16(request->payload) : 0u;

			ret = ol_storage_list_page(payload, sizeof(payload),
						   request->type == OLP_MIRROR_LIST, skip);
			length = ret;
		}
		break;
	case OLP_MIRROR_READ:
	case OLP_READ_FILE:
		if (from_ble) {
			ret = -ENOTSUP;
			break;
		}
		response_type = request->type == OLP_MIRROR_READ ? OLP_MIRROR_DATA : OLP_FILE_DATA;
		{
			size_t data_length = 0;
			ret = ol_storage_read(request->payload, request->length,
					      request->type == OLP_MIRROR_READ,
					      payload, sizeof(payload), &data_length);
			length = data_length;
		}
		break;
	default:
		ret = -ENOTSUP;
		break;
	}
	if (ret < 0) {
		payload[0] = ret == -ENOTSUP ? OLP_ERR_UNSUPPORTED :
			ret == -ESTALE ? OLP_ERR_INCOMPLETE :
			ret == -EBUSY ? OLP_ERR_IO :
			ret == -ENOENT ? OLP_ERR_NOT_FOUND :
			ret == -EIO || ret == -ENODEV || ret == -ENOSPC ? OLP_ERR_STORAGE : OLP_ERR_BAD_ARGUMENT;
		payload[1] = (uint8_t)-ret;
		send_response(from_ble,OLP_ERROR, request->sequence, payload, 2);
		return ret;
	}
	return send_response(from_ble, response_type, request->sequence, payload, length);
}

int main(void)
{
	int ret;
	const struct gpio_dt_spec blue_led = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
	const struct gpio_dt_spec red_led = GPIO_DT_SPEC_GET(DT_ALIAS(led1), gpios);
	const struct gpio_dt_spec green_led = GPIO_DT_SPEC_GET(DT_ALIAS(led2), gpios);
	bool yellow_on = false;
	bool push_sample_next = true;
	uint32_t next_yellow_toggle_ms;

	ol_config_init(&configuration);
	ol_control_init();
	ol_sensors_init();
	ol_telemetry_init();
	ol_sensors_sample(&configuration, &latest);
	ol_storage_poll();
#if defined(CONFIG_OPEN_LOGGER_DIAGNOSTICS)
	ol_diagnostics_run_boot();
#endif
	ol_ble_set_command_handler(command_received);
	ret = ol_ble_init();
	if (ret) {
		LOG_ERR("BLE unavailable: %d", ret);
	}
	/* USB can still start an LR2021 session if phone BLE is unavailable. */
	ol_sync_init();
	ol_vision_init();
	ret = ol_serial_init(command_received);
	if (ret) {
		LOG_ERR("UART unavailable: %d", ret);
	}
	ol_telemetry_start();
	/* Red + green = yellow. This firmware heartbeat replaces the blue LED blink. */
	if (gpio_is_ready_dt(&blue_led)) {
		gpio_pin_configure_dt(&blue_led, GPIO_OUTPUT_INACTIVE);
	}
	if (gpio_is_ready_dt(&red_led) && gpio_is_ready_dt(&green_led)) {
		gpio_pin_configure_dt(&red_led, GPIO_OUTPUT_INACTIVE);
		gpio_pin_configure_dt(&green_led, GPIO_OUTPUT_INACTIVE);
		yellow_on = true;
		gpio_pin_set_dt(&red_led, 1);
		gpio_pin_set_dt(&green_led, 1);
	}
	next_yellow_toggle_ms = k_uptime_get_32() + 250;
	LOG_INF("Open Logger %s started; demo=%d; heartbeat=yellow 250ms", OL_APP_VERSION,
		configuration.demo);

	/* Sampling and live UART pushes may take several milliseconds. Let
	 * the radio (1) and its SD worker (3) preempt them after startup. */
	k_thread_priority_set(k_current_get(), K_PRIO_PREEMPT(4));
	for (;;) {
		uint32_t now = k_uptime_get_32();
		struct ol_config config;
		uint8_t power_mode;

		k_mutex_lock(&config_mutex, K_FOREVER);
		config = configuration;
		k_mutex_unlock(&config_mutex);
		power_mode = ol_control_power_mode();

		if (power_mode == OL_POWER_ULTRA_LOW) {
			/* Software ultra-low mode: keep BLE alive, suspend sampling/logging. */
			goto heartbeat;
		}
		struct ol_telemetry audio;
		ol_telemetry_snapshot(&audio);
#if IS_ENABLED(CONFIG_OPEN_LOGGER_GROVE_EVENT_TRIGGER)
		struct sscma_classes_result classification;
		uint32_t inference_sequence;
		uint32_t inference_age_ms;

		if (ol_vision_classification(&classification, &inference_sequence, &inference_age_ms)) {
			bool species = classification.count > 0 && classification.predictions[0].target >= 3 &&
				classification.predictions[0].score >= 50;
			bool cooldown_ok = !has_sound_capture ||
				(now - last_sound_capture_ms) >= CONFIG_OPEN_LOGGER_AUDIO_CAPTURE_COOLDOWN_MS;

			if (species && inference_sequence != last_grove_event_sequence && cooldown_ok &&
			    power_mode == OL_POWER_ACTIVE && !ol_sync_active() && event_q_count == 0) {
				last_grove_event_sequence = inference_sequence;
				queue_observation(now, &audio, &classification, inference_sequence);
			}
		}
#else
		if (audio.sound_events != last_sound_event) {
			last_sound_event = audio.sound_events;
			if (power_mode == OL_POWER_ACTIVE && !ol_sync_active()) {
				queue_observation(now, &audio, NULL, 0);
			}
		}
#endif
		if (event_q_count > 0u && !ol_sync_active()) {
			struct ol_pending_event *ev = &event_queue[event_q_head];

			if (audio.mic_rms > ev->rms_max) {
				ev->rms_max = audio.mic_rms;
			}
			if (audio.mic_peak > ev->peak_max) {
				ev->peak_max = audio.mic_peak;
			}
			if (power_mode != OL_POWER_ACTIVE) {
				publish_observation_manifest(ev, now, "skipped_power", NULL, 0, 0, -ECANCELED);
				event_q_head = (event_q_head + 1u) % EVENT_QUEUE_CAP;
				event_q_count--;
			} else if (ev->stage == EV_QUEUED) {
				bool cooldown_ok = !has_sound_capture ||
					(now - last_sound_capture_ms) >= CONFIG_OPEN_LOGGER_AUDIO_CAPTURE_COOLDOWN_MS;

				if ((int32_t)(now - ev->deadline_ms) >= 0) {
					publish_observation_manifest(ev, now, "skipped_timeout", NULL, 0, 0, -ETIMEDOUT);
					event_q_head = (event_q_head + 1u) % EVENT_QUEUE_CAP;
					event_q_count--;
				} else if (cooldown_ok) {
					uint8_t action = 3;
					uint8_t response[102];
					int capture = ol_vision_command(&action, 1, response, false);

					if (capture >= 0) {
						ev->capture_before = sys_get_le32(response + 16);
						ev->deadline_ms = now + 3500u;
						ev->stage = EV_CAPTURING;
						last_sound_capture_ms = now;
						has_sound_capture = true;
					} else if (capture != -EBUSY) {
						publish_observation_manifest(ev, now, "failed", NULL, 0, 0, capture);
						event_q_head = (event_q_head + 1u) % EVENT_QUEUE_CAP;
						event_q_count--;
						if (capture != -ENODEV) {
							LOG_WRN("Acoustic snapshot trigger failed: %d", capture);
						}
					}
				}
			} else if (ev->stage == EV_CAPTURING) {
				uint8_t response[102];
				int st = ol_vision_command(NULL, 0, response, false);
				bool busy = st >= 60 ? ((response[1] & 0x10u) != 0u) : false;

				if (st >= 60 && !busy) {
					char saved_name[13] = {0};
					uint32_t jpg_len = sys_get_le32(response + 20);
					uint32_t jpg_crc = sys_get_le32(response + 24);
					uint8_t cap_err = response[28];
					uint8_t save_err = response[29];

					memcpy(saved_name, response + 48, 12);
					saved_name[12] = '\0';
					int err = cap_err ? -(int)cap_err : (save_err ? -(int)save_err : 0);
					publish_observation_manifest(
						ev, now,
						(err == 0 && saved_name[0]) ? "ok" : "partial",
						saved_name, jpg_len, jpg_crc, err);
					event_q_head = (event_q_head + 1u) % EVENT_QUEUE_CAP;
					event_q_count--;
				} else if ((int32_t)(now - ev->deadline_ms) >= 0) {
					publish_observation_manifest(ev, now, "partial_timeout", NULL, 0, 0, -ETIMEDOUT);
					event_q_head = (event_q_head + 1u) % EVENT_QUEUE_CAP;
					event_q_count--;
				}
			}
		}
		if (now - last_sample_ms >= config.sample_period_ms) {
			last_sample_ms = now;
			struct ol_sample snapshot;
			struct ol_log_record record = {0};
			struct ol_telemetry telemetry;
			int env_error;

			k_mutex_lock(&sample_mutex, K_FOREVER);
			ol_sensors_sample(&config, &latest);
			if (!config.demo && ol_vision_count(&latest.vision_events, &record.vision)) {
				latest.available |= OL_SENSOR_VISION;
			}
			snapshot = latest;
			k_mutex_unlock(&sample_mutex);
			/* Unified CSV row: environment sample + live IMU/MIC state +
			 * battery facts. One row is one snapshot in time.
			 */
			record.sample = snapshot;
			if ((snapshot.available & OL_SENSOR_ENVIRONMENT) != 0) {
				record.log_valid |= OL_LOG_ENV;
			}
			env_error = ol_sensors_last_error();
			record.env_error = (uint8_t)MIN(env_error, 255);
			ol_telemetry_snapshot(&telemetry);
			if (!config.demo) {
				record.sample.sound_events = telemetry.sound_events;
				k_mutex_lock(&sample_mutex, K_FOREVER);
				latest.sound_events = telemetry.sound_events;
				k_mutex_unlock(&sample_mutex);
			}
			if (telemetry.imu_error == 0 && telemetry.imu_age_ms < OL_TELEMETRY_STALE_MS) {
				record.log_valid |= OL_LOG_IMU;
				memcpy(record.accel_mg, telemetry.accel_mg, sizeof(record.accel_mg));
				memcpy(record.gyro_mdps, telemetry.gyro_mdps, sizeof(record.gyro_mdps));
			}
			record.imu_error = telemetry.imu_error;
			if (telemetry.mic_error == 0 && telemetry.mic_age_ms < OL_TELEMETRY_STALE_MS) {
				record.log_valid |= OL_LOG_MIC;
				record.mic_rms = telemetry.mic_rms;
				record.mic_peak = telemetry.mic_peak;
			}
			record.mic_error = telemetry.mic_error;
			if (!config.demo) {
				/* Real battery facts replace the zeroed slots; demo mode
				 * keeps the fabricated demo battery values consistent.
				 */
				ol_control_battery_snapshot(&record.sample.battery_mv,
							    &record.sample.battery_percent,
							    &record.charge_state);
				if (record.sample.battery_mv != 0) {
					record.log_valid |= OL_LOG_BATTERY_MV;
				}
				if (record.charge_state != OL_CHARGE_UNKNOWN) {
					record.log_valid |= OL_LOG_CHARGE;
				}
				k_mutex_lock(&sample_mutex, K_FOREVER);
				latest.battery_mv = record.sample.battery_mv;
				latest.battery_percent = record.sample.battery_percent;
				k_mutex_unlock(&sample_mutex);
			}
			if (config.logging && (int32_t)(now - next_storage_ms) >= 0) {
				ret = ol_storage_append(&record);
				if (ret && ret != -EIO && ret != -EBUSY) {
					LOG_WRN("Log write failed: %d", ret);
				}
				next_storage_ms = now + 5000;
			}
		}
		if (power_mode == OL_POWER_ACTIVE && config.live_period_ms &&
		    now - last_live_ms >= config.live_period_ms) {
			last_live_ms = now;
			if (push_sample_next) {
				uint8_t payload[44];
				uint32_t sequence;
				int length;

				k_mutex_lock(&sample_mutex, K_FOREVER);
				length = ol_sensors_serialize(&latest, payload, sizeof(payload));
				sequence = latest.sequence;
				k_mutex_unlock(&sample_mutex);
				if (length > 0) {
					/* Push the latest environment sample. Hosts only listen. */
					ol_serial_send(OLP_SAMPLE, (uint16_t)sequence, payload, length);
					ol_ble_notify(OLP_SAMPLE, (uint16_t)sequence, payload, length);
				}
			} else {
				uint8_t payload[OL_TELEMETRY_SIZE];
				ret = ol_telemetry_serialize(payload, sizeof(payload), ol_storage_mounted());
				if (ret > 0) {
					/* Push IMU/MIC telemetry; no host request is needed. */
					ol_serial_send(OLP_TELEMETRY, 0, payload, ret);
					ol_ble_notify(OLP_TELEMETRY, 0, payload, ret);
				}
			}
			push_sample_next = !push_sample_next;
		}
heartbeat:
		if (gpio_is_ready_dt(&red_led) && gpio_is_ready_dt(&green_led) &&
		    (int32_t)(now - next_yellow_toggle_ms) >= 0) {
			yellow_on = !yellow_on;
			gpio_pin_set_dt(&red_led, yellow_on);
			gpio_pin_set_dt(&green_led, yellow_on);
			next_yellow_toggle_ms = now + 250;
		}
		k_msleep(25);
		static uint32_t last_sd_poll;
		/* Check the socket frequently so card insertion wakes a pending mount. */
		if (ol_control_power_mode() != OL_POWER_ULTRA_LOW &&
		    now - last_sd_poll >= 250) {
			last_sd_poll = now;
			ol_storage_poll();
		}
	}
}
