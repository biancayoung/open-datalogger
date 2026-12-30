/* SPDX-License-Identifier: Apache-2.0 */
#include "olp.h"

#include <errno.h>
#include <string.h>
#include <zephyr/sys/crc.h>

void olp_put_le32(uint8_t *out, uint32_t value)
{
	out[0] = value;
	out[1] = value >> 8;
	out[2] = value >> 16;
	out[3] = value >> 24;
}

uint32_t olp_get_le32(const uint8_t *in)
{
	return (uint32_t)in[0] | ((uint32_t)in[1] << 8) |
	       ((uint32_t)in[2] << 16) | ((uint32_t)in[3] << 24);
}

uint16_t olp_crc16(const uint8_t *data, size_t length)
{
	return crc16_ccitt(0xffff, data, length);
}

int olp_parse(uint8_t *buffer, size_t length, struct olp_frame *frame)
{
	uint16_t payload_length;
	size_t total;
	uint16_t expected;

	if (length < 2) {
		return 0;
	}
	if (buffer[0] != 'O' || buffer[1] != 'L') {
		return -EBADMSG;
	}
	if (length < OLP_HEADER_SIZE) {
		return 0;
	}
	if (buffer[2] != OLP_VERSION) {
		return -EPROTONOSUPPORT;
	}
	payload_length = (uint16_t)buffer[4] | ((uint16_t)buffer[5] << 8);
	if (payload_length > OLP_MAX_PAYLOAD) {
		return -EMSGSIZE;
	}
	total = OLP_HEADER_SIZE + payload_length + OLP_CRC_SIZE;
	if (length < total) {
		return 0;
	}
	expected = (uint16_t)buffer[total - 2] | ((uint16_t)buffer[total - 1] << 8);
	if (olp_crc16(buffer, total - OLP_CRC_SIZE) != expected) {
		return -EBADMSG;
	}
	frame->type = buffer[3];
	frame->sequence = (uint16_t)buffer[6] | ((uint16_t)buffer[7] << 8);
	frame->payload = buffer + OLP_HEADER_SIZE;
	frame->length = payload_length;
	return total;
}

size_t olp_encode(uint8_t type, uint16_t sequence, const uint8_t *payload,
		  size_t length, uint8_t *out, size_t capacity)
{
	size_t total;
	uint16_t crc;

	if (length > OLP_MAX_PAYLOAD) {
		return 0;
	}
	total = OLP_HEADER_SIZE + length + OLP_CRC_SIZE;
	if (capacity < total || (length && payload == NULL)) {
		return 0;
	}
	out[0] = 'O';
	out[1] = 'L';
	out[2] = OLP_VERSION;
	out[3] = type;
	out[4] = length;
	out[5] = length >> 8;
	out[6] = sequence;
	out[7] = sequence >> 8;
	if (length) {
		memcpy(out + OLP_HEADER_SIZE, payload, length);
	}
	crc = olp_crc16(out, OLP_HEADER_SIZE + length);
	out[total - 2] = crc;
	out[total - 1] = crc >> 8;
	return total;
}

size_t olp_put_text(char *out, size_t capacity, size_t offset, const char *text)
{
	size_t length = strlen(text);

	if (offset >= capacity) {
		return offset;
	}
	if (length > capacity - offset - 1) {
		length = capacity - offset - 1;
	}
	memcpy(out + offset, text, length);
	out[offset + length] = '\0';
	return offset + length;
}
