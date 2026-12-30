#pragma once

#include <zephyr/data/json.h>
#include <stdint.h>

/* Negative states must never be confused with a closed fist. */
enum finger_state {
	FINGER_OTHER_MODEL = -5,
	FINGER_MULTIPLE = -4,
	FINGER_INVALID = -3,
	FINGER_WAIT = -2,
	FINGER_NONE = -1,
};

struct finger_result {
	uint8_t mask;  /* thumb ... little finger, starting at bit zero */
	uint8_t score;
	uint8_t xy[42]; /* 21 points scaled to their hand bounding box */
};

struct finger_filter {
	int last;
	int stable;
	uint8_t repeats;
};

/* Count a single hand in an SSCMA INVOKE data object. */
int fingers_read(const struct json_token *data, struct finger_result *result);
int fingers_update(struct finger_filter *state, int sample);
