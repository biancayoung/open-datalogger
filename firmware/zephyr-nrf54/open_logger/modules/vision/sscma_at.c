/* SSCMA-Micro: tagged requests and CR/JSON/LF replies on one I2C bus. */
#include "sscma_at.h"
#include "sscma_i2c.h"

#include <zephyr/kernel.h>
#include <zephyr/sys/base64.h>
#include <zephyr/sys/printk.h>
#include <string.h>

#define RESPONSE_MS 4000
#define EVENT_MS    20000

/* The logger UART carries framed OLP packets exclusively. */
#ifdef CONFIG_OPEN_LOGGER_LIVE_TELEMETRY
#define SSCMA_TRACE(...) do { } while (0)
#else
#define SSCMA_TRACE printk
#endif

static bool log_invoke = true;

void sscma_log_invoke(bool enable)
{
	log_invoke = enable;
}

/* A base64 JPEG can span many I2C reads. Keep unread bytes after each LF.
 * The 16 KiB decoded-photo cap needs at most 21,848 base64 bytes plus JSON. */
#define SSCMA_JSON_CAP (24 * 1024)
static char frame[SSCMA_JSON_CAP];
static struct {
	char buf[SSCMA_MAX_PL];
	int offset, len, pending;
} rx;

struct header {
	int type;
	int code;
	struct json_obj_token name;
};

static const struct json_obj_descr fields[] = {
	JSON_OBJ_DESCR_PRIM(struct header, type, JSON_TOK_NUMBER),
	JSON_OBJ_DESCR_PRIM(struct header, code, JSON_TOK_NUMBER),
	JSON_OBJ_DESCR_PRIM(struct header, name, JSON_TOK_OPAQUE),
};

static int refill(const struct i2c_dt_spec *bus)
{
	if (rx.pending == 0) {
		int n = sscma_available(bus);

		if (n <= 0) {
			return n;
		}
		rx.pending = n;
	}

	int got = sscma_read(bus, rx.buf, MIN(rx.pending, SSCMA_MAX_PL));

	if (got > 0) {
		rx.offset = 0;
		rx.len = got;
		rx.pending -= got;
	}
	return got;
}

static int next_frame(const struct i2c_dt_spec *bus, int64_t deadline)
{
	size_t used = 0;
	bool overflow = false;

	while (k_uptime_get() < deadline) {
		if (rx.offset == rx.len) {
			int ret = refill(bus);

			if (ret < 0) {
				return ret;
			}
			if (!ret) {
				k_msleep(10);
				continue;
			}
		}
		while (rx.offset < rx.len) {
			char c = rx.buf[rx.offset++];

			if (c == '\r') {
				used = 0;
				overflow = false;
			} else if (c == '\n') {
				if (overflow) {
					return -EMSGSIZE;
				}
				if (used && frame[used - 1] == '}') {
					frame[used] = '\0';
					return (int)used;
				}
				used = 0;
			} else if (used == sizeof(frame) - 1) {
				overflow = true;
			} else if (used || c == '{') {
				frame[used++] = c;
			}
		}
	}
	return -ETIMEDOUT;
}

static int extract_data(int len, struct json_token *data)
{
	struct json_obj json;
	struct json_obj_key_value kv;
	int ret = json_obj_separate_parse_init(&json, frame, len);

	while (ret == 0) {
		ret = json_obj_next_key_value(&json, &kv);
		if (ret || !kv.key) {
			break;
		}
		if (kv.key_len == 4 && !memcmp(kv.key, "data", 4)) {
			*data = kv.value;
			return 0;
		}
	}
	return -EBADMSG;
}

static int wait_reply(const struct i2c_dt_spec *bus, const char *name, int type,
		      struct json_token *data)
{
	int64_t deadline = k_uptime_get() + (type == 0 ? RESPONSE_MS : EVENT_MS);

	for (;;) {
		struct header h;
		int len = next_frame(bus, deadline);

		if (len < 0) {
			SSCMA_TRACE("RX: %s type=%d err=%d\n", name, type, len);
			return len;
		}
		if (json_obj_parse(frame, len, fields, ARRAY_SIZE(fields), &h) !=
		    BIT_MASK(ARRAY_SIZE(fields))) {
			SSCMA_TRACE("RX: malformed frame (%d bytes)\n", len);
			continue;
		}
		bool match = h.type == type && h.name.length == strlen(name) &&
			     !memcmp(h.name.start, name, h.name.length);
		const char *label __unused = !match ? "ASYNC" : type == 0 ? "RSP" : "EVENT";

		if (match && !h.code && !log_invoke && strstr(name, "@INVOKE")) {
			return data ? extract_data(len, data) : 0;
		}
		if (len <= 4096 && !strstr(frame, "\"image\"")) {
			SSCMA_TRACE("%s: %s\n", label, frame);
		} else {
			SSCMA_TRACE("%s: %.*s type=%d code=%d bytes=%d\n", label,
			       (int)MIN(h.name.length, 48U), h.name.start, h.type, h.code, len);
		}
		if (!match) {
			continue;
		}
		if (h.code != 0 || !data) {
			return h.code;
		}
		return extract_data(len, data);
	}
}

int sscma_at(const struct i2c_dt_spec *bus, const char *command, bool event,
	     struct json_token *data)
{
	static unsigned int seq;
	char line[64];
	int len = snprintk(line, sizeof(line), "AT+%u@%s\r\n", ++seq, command);

	if (len < 0 || (size_t)len >= sizeof(line)) {
		return -EINVAL;
	}

	int ret = sscma_write(bus, line, len);

	if (ret >= 0) {
		char *name = line + 3;

		name[strcspn(name, "=\r")] = '\0';
		ret = wait_reply(bus, name, 0, event ? NULL : data);
		if (!ret && event) {
			ret = wait_reply(bus, name, 1, data);
		}
	}
	if (ret < 0) {
		memset(&rx, 0, sizeof(rx));
		SSCMA_TRACE("AT+%s failed (%d)\n", command, ret);
	}
	return ret;
}

int sscma_snapshot(const struct i2c_dt_spec *bus, const uint8_t **jpeg, size_t *length)
{
	struct sample {
		struct json_obj_token image;
	} result;
	static const struct json_obj_descr sample_fields[] = {
		JSON_OBJ_DESCR_PRIM(struct sample, image, JSON_TOK_OPAQUE),
	};
	struct json_token data;
	int ret = sscma_at(bus, "SAMPLE=1", true, &data);

	if (ret) {
		return ret;
	}
	if (data.type != JSON_TOK_OBJECT_START ||
	    json_obj_parse(data.start, data.end - data.start, sample_fields,
			   ARRAY_SIZE(sample_fields), &result) != 1) {
		SSCMA_TRACE("SAMPLE: missing or invalid image field\n");
		return -EBADMSG;
	}

	/* In-place decode. A group of four input bytes yields at most three bytes. */
	uint8_t *bytes = (uint8_t *)result.image.start;
	size_t n = result.image.length;
	size_t size;

	if (!n || n % 4 || base64_decode(bytes, n, &size, bytes, n)) {
		SSCMA_TRACE("SAMPLE: invalid Base64 (%zu bytes)\n", n);
		return -EBADMSG;
	}
	/* WE2 SAMPLE may append zero padding after JPEG EOI. Only discard
	 * trailing zeroes. Reject truncated frames and non-zero trailers.
	 */
	size_t padded_size = size;

	while (size > 0 && bytes[size - 1] == 0) {
		--size;
	}
	if (size < 4 || bytes[0] != 0xff || bytes[1] != 0xd8 ||
	    bytes[size - 2] != 0xff || bytes[size - 1] != 0xd9) {
		SSCMA_TRACE("SAMPLE: invalid JPEG markers (decoded=%zu unpadded=%zu)\n",
		       padded_size, size);
		return -EBADMSG;
	}
	if (padded_size != size) {
		SSCMA_TRACE("SAMPLE: removed %zu trailing zero bytes after EOI\n", padded_size - size);
	}
	*jpeg = bytes;
	*length = size;
	return 0;
}
