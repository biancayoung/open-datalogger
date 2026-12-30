/* SPDX-License-Identifier: Apache-2.0 */
/* One J5 owner for SSCMA. Images are immutable between capture requests. */
#include "ol_integrated.h"
#include "ol_services.h"
#include "ol_control.h"
#include "sscma_at.h"
#include "sscma_i2c.h"
#include "sscma_classes.h"
#include "fingers.h"
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/crc.h>
#include <string.h>

#define VISION_SIZE 102
#define PHOTO_CAP (16 * 1024)
static const struct i2c_dt_spec bus = {
	.bus = DEVICE_DT_GET(DT_NODELABEL(i2c22)), .addr = SSCMA_VISION_ADDR,
};
static K_MUTEX_DEFINE(lock);
static K_SEM_DEFINE(wake, 0, 1);
static K_THREAD_STACK_DEFINE(stack, 5120);
static struct k_thread worker;
static uint8_t photo[PHOTO_CAP];
static struct {
	bool enabled, powered, present, busy, save, ble, hand;
	bool classification_valid;
	struct sscma_classes_result classification;
	uint8_t error, capture_error, save_error;
	char id[17], name[13];
	int raw, stable;
	struct finger_result result;
	uint32_t frames, time, number, length, crc;
} v = { .raw = FINGER_NONE, .stable = FINGER_NONE };
static struct finger_filter filter;

static uint8_t status_code(int ret)
{
	return MIN(255, ret < 0 ? -ret : ret);
}

static int identify(char id[17])
{
	struct json_token token;
	int ret = sscma_at(&bus, "ID?", false, &token);

	if (ret) {
		return ret;
	}
	if (token.type != JSON_TOK_STRING || token.end <= token.start ||
	    token.end - token.start > 16) {
		return -EBADMSG;
	}
	memcpy(id, token.start, token.end - token.start);
	ret = sscma_at(&bus, "NAME?", false, &token);
	if (ret) {
		return ret;
	}
	static const char model[] = "Grove Vision AI V2";

	return token.type == JSON_TOK_STRING && token.end - token.start == sizeof(model) - 1 &&
	       !memcmp(token.start, model, sizeof(model) - 1) ? 0 : -ENODEV;
}

static void unavailable(int err, bool powered)
{
	k_mutex_lock(&lock, K_FOREVER);
	v.powered = powered;
	v.present = false;
	v.hand = false;
	v.classification_valid = false;
	memset(&v.classification, 0, sizeof(v.classification));
	v.raw = v.stable = FINGER_NONE;
	v.result = (struct finger_result){0};
	v.error = status_code(err);
	v.id[0] = 0;
	filter = (struct finger_filter){0};
	if (v.busy) {
		v.capture_error = status_code(err ? err : -ENODEV);
		v.busy = false;
	}
	k_mutex_unlock(&lock);
}

static void snapshot(bool save, uint32_t ticket)
{
	const uint8_t *bytes;
	size_t len = 0;
	int ret = sscma_snapshot(&bus, &bytes, &len);

	if (!ret && len > sizeof(photo)) {
		ret = -EMSGSIZE;
	}
	/* No reader can access photo while busy. Preserve a copy across INVOKEs. */
	if (!ret) {
		memcpy(photo, bytes, len);
	}
	ol_control_grove_release();
	char name[13] = {0};
	int saved = !ret && save ? ol_storage_save_photo(photo, len, name) : 0;
	uint32_t crc = ret ? 0 : crc32_ieee(photo, len);

	k_mutex_lock(&lock, K_FOREVER);
	if (ticket != v.number) {
		v.busy = false;
		k_mutex_unlock(&lock);
		return;
	}
	v.length = ret ? 0 : len;
	v.crc = crc;
	v.capture_error = status_code(ret);
	v.save_error = status_code(saved);
	memcpy(v.name, name, sizeof(v.name));
	v.busy = false;
	k_mutex_unlock(&lock);
}

static void run(void *p1, void *p2, void *p3)
{
	ARG_UNUSED(p1);
	ARG_UNUSED(p2);
	ARG_UNUSED(p3);
	sscma_log_invoke(false);
	for (;;) {
		k_mutex_lock(&lock, K_FOREVER);
		bool enabled = v.enabled;
		bool ready = v.present;
		bool shot = v.busy;
		bool save = v.save;
		uint32_t ticket = v.number;
		k_mutex_unlock(&lock);

		if (!enabled || ol_control_power_mode() != OL_POWER_ACTIVE ||
		    !ol_control_grove_acquire(OL_GROVE_VOLTAGE_5V)) {
			unavailable(enabled ? -EACCES : 0, false);
			k_sem_take(&wake, K_MSEC(400));
			continue;
		}
		if (!ready) {
			char id[17] = {0};
			int ret = identify(id);

			ol_control_grove_release();
			if (ret) {
				unavailable(ret, true);
				k_sem_take(&wake, K_SECONDS(1));
			} else {
				k_mutex_lock(&lock, K_FOREVER);
				v.powered = v.present = true;
				v.error = 0;
				memcpy(v.id, id, sizeof(id));
				k_mutex_unlock(&lock);
			}
			continue;
		}
		if (shot) {
			snapshot(save, ticket);
			continue;
		}
		struct json_token data;
		int ret = sscma_at(&bus, "INVOKE=1,0,1", true, &data);

		ol_control_grove_release();
		if (ret < 0 || (!ret && data.type != JSON_TOK_OBJECT_START)) {
			unavailable(ret ? ret : -EBADMSG, true);
			k_sem_take(&wake, K_SECONDS(1));
			continue;
		}
		struct finger_result result = {0};
		struct sscma_classes_result classification;
		int classes_status = ret ? -ENOTSUP : sscma_classes_read(&data, &classification);
		int raw = ret ? FINGER_OTHER_MODEL : fingers_read(&data, &result);

		k_mutex_lock(&lock, K_FOREVER);
		v.raw = raw;
		v.hand = classes_status != 0 && raw != FINGER_OTHER_MODEL;
		v.classification_valid = classes_status == 0;
		if (v.classification_valid) {
			v.classification = classification;
		} else {
			memset(&v.classification, 0, sizeof(v.classification));
		}
		v.stable = fingers_update(&filter, raw);
		v.result = result;
		v.error = status_code(ret);
		if (!ret) {
			v.frames++;
			v.time = k_uptime_get_32();
		}
		k_mutex_unlock(&lock);
		k_sem_take(&wake, ret ? K_SECONDS(1) : K_MSEC(60));
	}
}

void ol_vision_init(void)
{
	v.enabled = IS_ENABLED(CONFIG_OPEN_LOGGER_VISION_BOOT);
	if (IS_ENABLED(CONFIG_OPEN_LOGGER_GROVE_5V) && device_is_ready(bus.bus)) {
		/* Service the next SSCMA I2C phase between long SD writes.
		 * The radio worker remains at higher priority (1). */
		k_thread_create(&worker, stack, K_THREAD_STACK_SIZEOF(stack), run,
				NULL, NULL, NULL, K_PRIO_PREEMPT(2), 0, K_NO_WAIT);
		k_thread_name_set(&worker, "vision");
	}
}

void ol_vision_ble_disconnected(void)
{
	k_mutex_lock(&lock, K_FOREVER);
	if (v.ble) {
		v.ble = false;
		v.length = 0;
		v.crc = 0;
		v.number++;
	}
	k_mutex_unlock(&lock);
}

bool ol_vision_count(uint32_t *events, struct ol_vision_sample *sample)
{
	k_mutex_lock(&lock, K_FOREVER);
	bool ok = v.enabled && v.present && !v.error && v.frames &&
		  k_uptime_get_32() - v.time < 3000;
	if (ok) {
		*events = v.frames;
		*sample = (struct ol_vision_sample){v.stable, v.raw, v.result.mask, v.result.score};
	}
	k_mutex_unlock(&lock);
	return ok;
}

bool ol_vision_classification(struct sscma_classes_result *result, uint32_t *sequence,
			      uint32_t *age_ms)
{
	k_mutex_lock(&lock, K_FOREVER);
	uint32_t age = k_uptime_get_32() - v.time;
	bool ok = v.enabled && v.present && !v.error && v.classification_valid &&
		  v.frames && age < 3000;

	if (ok) {
		*result = v.classification;
		*sequence = v.frames;
		*age_ms = age;
	}
	k_mutex_unlock(&lock);
	return ok;
}

int ol_vision_command(const uint8_t *data, size_t len, uint8_t *out, bool ble)
{
	bool capable = IS_ENABLED(CONFIG_OPEN_LOGGER_GROVE_5V) && device_is_ready(bus.bus);
	int ret = VISION_SIZE;

	if (len > 1 || (len && data[0] > 3)) {
		return -EINVAL;
	}
	k_mutex_lock(&lock, K_FOREVER);
	if (len) {
		if (!capable) {
			ret = -ENOTSUP;
			goto done;
		}
		if (v.busy) {
			ret = -EBUSY;
			goto done;
		}
		if (data[0] <= 1) {
			v.enabled = data[0];
			if (!v.enabled) {
				v.length = 0;
				v.name[0] = 0;
			}
		} else {
			if (!v.enabled || !v.present || ol_control_power_mode() != OL_POWER_ACTIVE) {
				ret = -ENODEV;
				goto done;
			}
			if (data[0] == 3 && (!ol_storage_mounted() || ol_sync_active())) {
				ret = ol_storage_mounted() ? -EBUSY : -ENODEV;
				goto done;
			}
			v.busy = true;
			v.save = data[0] == 3;
			v.ble = ble;
			if (++v.number == 0) {
				v.number++;
			}
			v.capture_error = v.save_error = 0;
			v.length = v.crc = 0;
			memset(v.name, 0, sizeof(v.name));
		}
		k_sem_give(&wake);
	}
	memset(out, 0, VISION_SIZE);
	out[0] = 1;
	out[1] = capable | v.powered << 1 | v.enabled << 2 | v.present << 3 |
		 v.busy << 4 | (v.length != 0) << 5 | (v.name[0] != 0) << 6 | v.hand << 7;
	out[2] = v.error;
	out[3] = (uint8_t)v.stable;
	out[4] = (uint8_t)v.raw;
	out[5] = v.result.mask;
	out[6] = v.result.score;
	out[7] = v.raw >= 0 ? 21 : 0;
	sys_put_le32(v.frames, out + 8);
	sys_put_le32(v.frames ? k_uptime_get_32() - v.time : UINT32_MAX, out + 12);
	sys_put_le32(v.number, out + 16);
	sys_put_le32(v.length, out + 20);
	sys_put_le32(v.crc, out + 24);
	out[28] = v.capture_error;
	out[29] = v.save_error;
	memcpy(out + 32, v.id, strlen(v.id));
	memcpy(out + 48, v.name, strlen(v.name));
	memcpy(out + 60, v.result.xy, sizeof(v.result.xy));
done:
	k_mutex_unlock(&lock);
	return ret;
}

int ol_photo_read(const uint8_t *data, size_t len, uint8_t *out, size_t capacity, bool ble)
{
	if (len != 8 || capacity <= 8) {
		return -EINVAL;
	}
	uint32_t number = sys_get_le32(data);
	uint32_t offset = sys_get_le32(data + 4);
	int ret = -ESTALE;

	k_mutex_lock(&lock, K_FOREVER);
	if (number && number == v.number && !v.busy && v.ble == ble && offset < v.length) {
		size_t n = MIN(v.length - offset, MIN(capacity - 8, ble ? 220u : 504u));
		sys_put_le32(number, out);
		sys_put_le32(offset, out + 4);
		memcpy(out + 8, photo + offset, n);
		ret = n + 8;
	}
	k_mutex_unlock(&lock);
	return ret;
}
