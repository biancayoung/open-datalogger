/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include "lr24_radio.h"
#include <stdbool.h>

/* Header OL/24 + fresh CCM nonce, encrypted type/session/sequence/body, tag. */
#define LR24_BODY_MAX (LR24_MAX_PACKET - 3 - 12 - 21 - 16)

struct lr24_msg {
	uint64_t client;
	uint64_t server;
	uint32_t seq;
	uint8_t type;
	uint16_t len;
	uint8_t data[LR24_BODY_MAX];
};

int lr24_packet_open(void);
void lr24_packet_close(void);
int lr24_encode(const struct lr24_msg *msg, uint8_t frame[LR24_MAX_PACKET]);
int lr24_send_msg(const struct lr24_msg *msg);
int lr24_recv_msg(struct lr24_msg *msg, int timeout_ms, int16_t *rssi);
int lr24_session_id(uint64_t *id);
