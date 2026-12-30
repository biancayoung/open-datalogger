/* SPDX-License-Identifier: Apache-2.0 */
#include "sscma_classes.h"

#include <errno.h>
#include <string.h>

struct cursor {
	const char *p;
	const char *end;
};

static void skip_space(struct cursor *cursor)
{
	while (cursor->p < cursor->end && strchr(" \r\n\t", *cursor->p)) {
		cursor->p++;
	}
}

static bool take(struct cursor *cursor, char expected)
{
	skip_space(cursor);
	if (cursor->p == cursor->end || *cursor->p != expected) {
		return false;
	}
	cursor->p++;
	return true;
}

static bool number(struct cursor *cursor, unsigned int maximum, unsigned int *value)
{
	unsigned int parsed = 0;
	const char *start;

	skip_space(cursor);
	start = cursor->p;
	while (cursor->p < cursor->end && *cursor->p >= '0' && *cursor->p <= '9') {
		parsed = parsed * 10u + (unsigned int)(*cursor->p++ - '0');
		if (parsed > maximum) {
			return false;
		}
	}
	if (cursor->p == start) {
		return false;
	}
	*value = parsed;
	return true;
}

static int parse_classes(struct cursor cursor, struct sscma_classes_result *result)
{
	if (!take(&cursor, '[')) {
		return -EBADMSG;
	}
	if (take(&cursor, ']')) {
		return cursor.p == cursor.end ? 0 : -EBADMSG;
	}
	for (;;) {
		unsigned int score;
		unsigned int target;

		if (result->count == SSCMA_CLASSES_MAX) {
			return -EMSGSIZE;
		}
		if (!take(&cursor, '[') || !number(&cursor, 100u, &score) ||
		    !take(&cursor, ',') || !number(&cursor, 255u, &target) ||
		    !take(&cursor, ']')) {
			return -EBADMSG;
		}
		for (size_t i = 0; i < result->count; i++) {
			if (result->predictions[i].target == target) {
				return -EBADMSG;
			}
		}
		result->predictions[result->count].score = (uint8_t)score;
		result->predictions[result->count].target = (uint8_t)target;
		result->count++;
		if (take(&cursor, ']')) {
			return cursor.p == cursor.end ? 0 : -EBADMSG;
		}
		if (!take(&cursor, ',')) {
			return -EBADMSG;
		}
	}
}

static int parse_performance(struct cursor cursor, struct sscma_classes_result *result)
{
	unsigned int values[3];

	if (!take(&cursor, '[') || !number(&cursor, UINT16_MAX, &values[0]) ||
	    !take(&cursor, ',') || !number(&cursor, UINT16_MAX, &values[1]) ||
	    !take(&cursor, ',') || !number(&cursor, UINT16_MAX, &values[2]) ||
	    !take(&cursor, ']')) {
		return -EBADMSG;
	}
	result->preprocess_ms = (uint16_t)values[0];
	result->inference_ms = (uint16_t)values[1];
	result->postprocess_ms = (uint16_t)values[2];
	result->performance_valid = true;
	return cursor.p == cursor.end ? 0 : -EBADMSG;
}

int sscma_classes_read(const struct json_token *data, struct sscma_classes_result *result)
{
	struct json_obj object;
	struct json_obj_key_value kv;
	bool found = false;
	int ret = -ENOTSUP;

	if (!data || !result || data->type != JSON_TOK_OBJECT_START) {
		return -EINVAL;
	}
	memset(result, 0, sizeof(*result));
	if (json_obj_separate_parse_init(&object, data->start, data->end - data->start)) {
		return -EBADMSG;
	}
	while (json_obj_next_key_value(&object, &kv) == 0) {
		if (!kv.key) {
			break;
		}
		if (kv.key_len == 7 && !memcmp(kv.key, "classes", 7)) {
			found = true;
			ret = parse_classes((struct cursor){kv.value.start, kv.value.end}, result);
			if (ret) {
				return ret;
			}
		} else if (kv.key_len == 4 && !memcmp(kv.key, "perf", 4)) {
			ret = parse_performance((struct cursor){kv.value.start, kv.value.end}, result);
			if (ret) {
				return ret;
			}
		}
	}
	return found ? ret : -ENOTSUP;
}
