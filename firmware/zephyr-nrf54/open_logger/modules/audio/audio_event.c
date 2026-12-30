/* SPDX-License-Identifier: Apache-2.0 */
#include "audio_event.h"

#include <math.h>
#include <string.h>

#define WARMUP_BLOCKS 10u
#ifndef CONFIG_OPEN_LOGGER_AUDIO_START_BLOCKS
#define CONFIG_OPEN_LOGGER_AUDIO_START_BLOCKS 2u
#endif
#define START_BLOCKS CONFIG_OPEN_LOGGER_AUDIO_START_BLOCKS
#define END_BLOCKS 5u
#ifndef CONFIG_OPEN_LOGGER_AUDIO_MIN_START_RMS
#define CONFIG_OPEN_LOGGER_AUDIO_MIN_START_RMS 120u
#endif
#define MIN_START_RMS CONFIG_OPEN_LOGGER_AUDIO_MIN_START_RMS
#ifndef CONFIG_OPEN_LOGGER_AUDIO_MIN_END_RMS
#define CONFIG_OPEN_LOGGER_AUDIO_MIN_END_RMS 60u
#endif
#define MIN_END_RMS CONFIG_OPEN_LOGGER_AUDIO_MIN_END_RMS
#ifndef CONFIG_OPEN_LOGGER_AUDIO_START_MULTIPLIER
#define CONFIG_OPEN_LOGGER_AUDIO_START_MULTIPLIER 4u
#endif
#define START_MULTIPLIER CONFIG_OPEN_LOGGER_AUDIO_START_MULTIPLIER
#ifndef CONFIG_OPEN_LOGGER_AUDIO_END_MULTIPLIER
#define CONFIG_OPEN_LOGGER_AUDIO_END_MULTIPLIER 2u
#endif
#define END_MULTIPLIER CONFIG_OPEN_LOGGER_AUDIO_END_MULTIPLIER

/* 1st-order high-pass coefficient in Q8: alpha = 184/256 (~0.719) -> fc ~ 1 kHz at 16 kHz. */
#define HPF_ALPHA_Q8 184
#define NOISE_RISE_HOLD_BLOCKS 4u

void ol_audio_hpf_reset(struct ol_audio_hpf *hpf)
{
	memset(hpf, 0, sizeof(*hpf));
}

uint32_t ol_audio_hpf_rms_peak(struct ol_audio_hpf *hpf, const int16_t *samples,
			       size_t count, uint16_t *peak_out)
{
	uint16_t peak = 0;
	uint64_t squares = 0;

	if (!count) {
		if (peak_out) {
			*peak_out = 0;
		}
		return 0;
	}

	int32_t prev_x = hpf->prev_x;
	int32_t prev_y = hpf->prev_y;

	for (size_t i = 0; i < count; ++i) {
		int32_t x = samples[i];
		int32_t y = (HPF_ALPHA_Q8 * (prev_y + x - prev_x)) >> 8;
		uint32_t mag = y < 0 ? (uint32_t)(-y) : (uint32_t)y;

		if (mag > UINT16_MAX) {
			mag = UINT16_MAX;
		}
		if (mag > peak) {
			peak = (uint16_t)mag;
		}
		squares += (uint64_t)((int64_t)y * (int64_t)y);
		prev_x = x;
		prev_y = y;
	}

	hpf->prev_x = prev_x;
	hpf->prev_y = prev_y;
	if (peak_out) {
		*peak_out = peak;
	}
	return (uint32_t)sqrt((double)squares / (double)count);
}

void ol_audio_event_reset(struct ol_audio_event *state)
{
	memset(state, 0, sizeof(*state));
}

static uint32_t start_threshold(const struct ol_audio_event *state)
{
	uint32_t start = state->noise_floor * START_MULTIPLIER;

	return start < MIN_START_RMS ? MIN_START_RMS : start;
}

static uint32_t end_threshold(const struct ol_audio_event *state, uint32_t start)
{
	uint32_t end = state->noise_floor * END_MULTIPLIER;

	if (end < MIN_END_RMS) {
		end = MIN_END_RMS;
	}
	/* Always preserve hysteresis even when sensitive profiles lower MIN_START_RMS. */
	if (end >= start) {
		end = start > 1u ? start / 2u : 1u;
	}
	return end;
}

static void track_noise(struct ol_audio_event *state, uint32_t rms)
{
	if (rms == state->noise_floor) {
		state->rise_hold = 0;
		return;
	}
	if (rms < state->noise_floor) {
		/* Fast downward recovery when ambient noise drops. */
		uint32_t delta = state->noise_floor - rms;
		uint32_t step = delta / 16u;

		state->noise_floor -= step ? step : 1u;
		state->rise_hold = 0;
		return;
	}
	/*
	 * Slow, gated upward adaptation: only track gentle ambient shifts
	 * (<= 2x current floor, or when floor is 0) so intermittent sub-threshold
	 * bird calls cannot drag noise_floor upward and deafen onset detection.
	 */
	if (state->noise_floor > 0u && rms > state->noise_floor * 2u) {
		return;
	}
	uint32_t delta = rms - state->noise_floor;
	uint32_t step = delta / 64u;

	if (step > 0u) {
		state->noise_floor += step;
		state->rise_hold = 0;
	} else {
		state->rise_hold++;
		if (state->rise_hold >= NOISE_RISE_HOLD_BLOCKS) {
			state->noise_floor += 1u;
			state->rise_hold = 0;
		}
	}
}

bool ol_audio_event_update(struct ol_audio_event *state, uint32_t rms, uint32_t now_ms)
{
	if (state->warmup < WARMUP_BLOCKS) {
		/* Cap warmup outliers (>3x current baseline) so calls at boot don't poison floor. */
		uint32_t sample = rms;

		if (state->warmup > 0u && state->noise_floor > 0u &&
		    sample > state->noise_floor * 3u) {
			sample = state->noise_floor * 3u;
		}
		state->noise_floor = (state->noise_floor * state->warmup + sample) /
			(state->warmup + 1u);
		state->warmup++;
		return false;
	}

	uint32_t start = start_threshold(state);

	if (!state->active) {
		state->above = rms >= start ? state->above + 1u : 0u;
		if (state->above >= START_BLOCKS) {
			state->active = true;
			state->events++;
			state->last_event_ms = now_ms;
			state->above = 0;
			state->below = 0;
			state->rise_hold = 0;
			return true;
		}
		if (rms < start) {
			track_noise(state, rms);
		}
		return false;
	}

	uint32_t end = end_threshold(state, start);

	state->below = rms <= end ? state->below + 1u : 0u;
	if (state->below >= END_BLOCKS) {
		state->active = false;
		state->below = 0;
	}
	return false;
}
