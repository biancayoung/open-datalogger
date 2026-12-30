/* Single-hand counter for Seeed WE2 Hand Pose Detection (21 landmarks). */
#include "fingers.h"

#include <stdbool.h>
#include <string.h>
#include <zephyr/sys/util.h>

#define LANDMARKS 21
#define MIN_HAND_SCORE 50
#define MIN_POINT_SCORE 25

struct point {
	int16_t x, y;
};

/* json_obj_next_key_value has already identified a bounded array span.
 * Consume only the two integer tuples used by SSCMA, never unbounded strings.
 */
struct cursor {
	const char *p;
	const char *end;
};

static void skip_space(struct cursor *c)
{
	while (c->p < c->end && strchr(" \r\n\t", *c->p)) {
		c->p++;
	}
}

static bool take(struct cursor *c, char expected)
{
	skip_space(c);
	if (c->p == c->end || *c->p != expected) {
		return false;
	}
	c->p++;
	return true;
}

static bool tuple(struct cursor *c, int *out, int n)
{
	if (!take(c, '[')) {
		return false;
	}
	for (int i = 0; i < n; ++i) {
		if (i && !take(c, ',')) {
			return false;
		}
		bool negative = take(c, '-');
		int v = 0;
		const char *start = c->p;

		while (c->p < c->end && *c->p >= '0' && *c->p <= '9') {
			v = v * 10 + *c->p++ - '0';
			if (v > 4096) {
				return false;
			}
		}
		if (c->p == start) {
			return false;
		}
		out[i] = negative ? -v : v;
	}
	return take(c, ']');
}

static int64_t dist2(struct point a, struct point b)
{
	int x = a.x - b.x;
	int y = a.y - b.y;

	return x * x + y * y;
}

/* Check the bend in the finger's own frame, independent of image rotation
 * and mirroring. Require at least 120 degrees at the middle joint.
 */
static bool straight(struct point base, struct point mid, struct point tip)
{
	int64_t a = dist2(base, mid);
	int64_t b = dist2(mid, tip);
	int64_t twice_dot = dist2(base, tip) - a - b;

	return a > 0 && b > 0 && twice_dot > 0 && twice_dot * twice_dot >= a * b;
}

static int classify(const struct point *p, struct finger_result *out)
{
	int64_t width = dist2(p[5], p[17]);
	int64_t palm = dist2(p[0], p[9]);
	int count = 0;

	if (width < 64 || palm < 64) {
		return FINGER_INVALID;
	}

	/* A folded thumb points across the palm. An extended thumb moves
	 * away from the little finger base, even with the hand tilted.
	 */
	int64_t span = dist2(p[4], p[17]);

	if (straight(p[2], p[3], p[4]) && span * 4 > width * 5 &&
	    span * 10 > dist2(p[3], p[17]) * 11 &&
	    dist2(p[4], p[2]) * 10 > width) {
		out->mask |= BIT(0);
		count++;
	}
	for (int finger = 1; finger <= 4; ++finger) {
		int base = finger * 4 + 1;
		struct point mid = p[base + 1];
		struct point tip = p[base + 3];

		if (straight(p[base], mid, tip) &&
		    dist2(p[0], tip) * 10 > dist2(p[0], mid) * 11 &&
		    dist2(p[base], tip) * 10 > dist2(p[base], mid) * 16) {
			out->mask |= BIT(finger);
			count++;
		}
	}
	return count;
}

static int parse_hand(struct cursor c, struct finger_result *out)
{
	struct point p[LANDMARKS];
	int box[6];
	uint32_t seen = 0;

	if (!take(&c, '[')) {
		return FINGER_INVALID;
	}
	if (take(&c, ']')) {
		return FINGER_NONE;
	}
	if (!take(&c, '[') || !tuple(&c, box, ARRAY_SIZE(box)) ||
	    !take(&c, ',') || !take(&c, '[') || box[2] <= 0 || box[3] <= 0 ||
	    box[4] < MIN_HAND_SCORE || box[4] > 100 || box[5] != 0) {
		return FINGER_INVALID;
	}
	out->score = box[4];
	for (int i = 0; i < LANDMARKS; i++) {
		int xyzi[4];

		if ((i && !take(&c, ',')) || !tuple(&c, xyzi, ARRAY_SIZE(xyzi))) {
			return FINGER_INVALID;
		}
		int id = xyzi[3];

		if (id < 0 || id >= LANDMARKS || (seen & BIT(id)) ||
		    xyzi[2] < MIN_POINT_SCORE || xyzi[2] > 100) {
			return FINGER_INVALID;
		}
		p[id] = (struct point){xyzi[0], xyzi[1]};
		seen |= BIT(id);
	}
	if (!take(&c, ']') || !take(&c, ']')) {
		return FINGER_INVALID;
	}
	if (take(&c, ',')) {
		return FINGER_MULTIPLE;
	}
	if (!take(&c, ']') || c.p != c.end) {
		return FINGER_INVALID;
	}
	/* Normalize to the square enclosing the detection, preserving aspect ratio. */
	int side = MAX(box[2], box[3]);

	for (int i = 0; i < LANDMARKS; ++i) {
		out->xy[2 * i] = CLAMP(128 + (p[i].x - box[0]) * 255 / side, 0, 255);
		out->xy[2 * i + 1] = CLAMP(128 + (p[i].y - box[1]) * 255 / side, 0, 255);
	}
	return classify(p, out);
}

int fingers_read(const struct json_token *data, struct finger_result *result)
{
	struct json_obj obj;
	struct json_obj_key_value kv;

	*result = (struct finger_result){0};
	if (data->type != JSON_TOK_OBJECT_START ||
	    json_obj_separate_parse_init(&obj, data->start, data->end - data->start)) {
		return FINGER_INVALID;
	}
	while (json_obj_next_key_value(&obj, &kv) == 0) {
		if (!kv.key) {
			return FINGER_OTHER_MODEL;
		}
		if (kv.key_len == 9 && !memcmp(kv.key, "keypoints", 9)) {
			return parse_hand((struct cursor){kv.value.start, kv.value.end}, result);
		}
	}
	return FINGER_INVALID;
}

int fingers_update(struct finger_filter *state, int sample)
{
	if (sample < 0) {
		*state = (struct finger_filter){.last = sample, .stable = FINGER_WAIT};
		return sample;
	}
	if (state->repeats == 0) {
		state->stable = FINGER_WAIT;
	}
	if (sample != state->last || !state->repeats) {
		state->last = sample;
		state->repeats = 1;
	} else {
		state->stable = sample;
		state->repeats = 2;
	}
	return state->stable;
}
