/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct ol_audio_hpf {
	int32_t prev_x;
	int32_t prev_y;
};

struct ol_audio_event {
	uint32_t noise_floor;
	uint32_t events;
	uint32_t last_event_ms;
	uint16_t warmup;
	uint8_t above;
	uint8_t below;
	uint8_t rise_hold;
	bool active;
};

void ol_audio_hpf_reset(struct ol_audio_hpf *hpf);
/* Compute 1 kHz high-pass-filtered RMS and peak on 16 kHz 16-bit mono PCM. */
uint32_t ol_audio_hpf_rms_peak(struct ol_audio_hpf *hpf, const int16_t *samples,
			       size_t count, uint16_t *peak_out);

void ol_audio_event_reset(struct ol_audio_event *state);
bool ol_audio_event_update(struct ol_audio_event *state, uint32_t rms, uint32_t now_ms);
