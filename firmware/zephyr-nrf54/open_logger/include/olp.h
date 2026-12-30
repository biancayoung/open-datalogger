/* SPDX-License-Identifier: Apache-2.0 */
#ifndef OPEN_LOGGER_PROTOCOL_H
#define OPEN_LOGGER_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OLP_VERSION 1u
#define OLP_MAX_FRAME 1024u
#define OLP_HEADER_SIZE 8u
#define OLP_CRC_SIZE 2u
#define OLP_MAX_PAYLOAD (OLP_MAX_FRAME - OLP_HEADER_SIZE - OLP_CRC_SIZE)

enum olp_type {
	OLP_PING = 0x01,
	OLP_GET_INFO = 0x02,
	OLP_GET_CONFIG = 0x03,
	OLP_SET_CONFIG = 0x04,
	OLP_GET_SAMPLE = 0x05,
	OLP_LIST_FILES = 0x06,
	OLP_READ_FILE = 0x07,
	OLP_GET_CONTROL = 0x08,
	OLP_SET_CONTROL = 0x09,
	OLP_GET_STORAGE = 0x0c,
	OLP_GET_TELEMETRY = 0x0d,
	OLP_RUN_DIAG = 0x0a,
	OLP_GET_DIAG = 0x0b,
	OLP_VISION = 0x10,
	OLP_PHOTO = 0x11,
	OLP_SYNC = 0x12,
	OLP_MIRROR_LIST = 0x13,
	OLP_MIRROR_READ = 0x14,
	OLP_SYNC_TIME = 0x15,
	OLP_SD_BENCH = 0x16,
	OLP_SET_TIME = 0x17,
	OLP_SD_RESULT = 0x96,
	OLP_TIME_STATE = 0x97,
	OLP_VISION_STATE = 0x90,
	OLP_PHOTO_DATA = 0x91,
	OLP_SYNC_STATE = 0x92,
	OLP_MIRROR_FILES = 0x93,
	OLP_MIRROR_DATA = 0x94,
	OLP_SYNC_TIMING = 0x95,
	OLP_PONG = 0x81,
	OLP_INFO = 0x82,
	OLP_CONFIG = 0x83,
	OLP_SAMPLE = 0x85,
	OLP_FILE_LIST = 0x86,
	OLP_FILE_DATA = 0x87,
	OLP_CONTROL_STATE = 0x88,
	OLP_STORAGE_STATE = 0x8c,
	OLP_TELEMETRY = 0x8d,
	OLP_DIAG_RESULT = 0x8a,
	OLP_DIAG_STATUS = 0x8b,
	OLP_ACK = 0x8e,
	OLP_ERROR = 0x8f,
};

enum olp_error {
	OLP_ERR_MALFORMED = 1,
	OLP_ERR_UNSUPPORTED = 2,
	OLP_ERR_NOT_FOUND = 3,
	OLP_ERR_STORAGE = 4,
	OLP_ERR_BAD_ARGUMENT = 5,
	OLP_ERR_IO = 6,
	OLP_ERR_INCOMPLETE = 7,
};

struct olp_frame {
	uint8_t type;
	uint16_t sequence;
	const uint8_t *payload;
	uint16_t length;
};

/* Returns consumed bytes, 0 for an incomplete frame, or a negative errno. */
int olp_parse(uint8_t *buffer, size_t length, struct olp_frame *frame);
size_t olp_encode(uint8_t type, uint16_t sequence, const uint8_t *payload,
		  size_t length, uint8_t *out, size_t capacity);
uint16_t olp_crc16(const uint8_t *data, size_t length);
size_t olp_put_text(char *out, size_t capacity, size_t offset, const char *text);
void olp_put_le32(uint8_t *out, uint32_t value);
uint32_t olp_get_le32(const uint8_t *in);

#ifdef __cplusplus
}
#endif
#endif
