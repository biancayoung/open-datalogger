/*
 * Minimal SSCMA-Micro I2C transport for Grove Vision AI V2 (WE2 / HX6538).
 *
 * Protocol derived from Seeed-Studio/Seeed_Arduino_SSCMA (MIT license):
 *   I2C 7-bit address 0x62, every transfer prefixed with 2 ms wait.
 *   Command frame: [0x10, cmd, len_hi, len_lo, payload..., 0x00, 0x00]
 *     cmd 0x02 WRITE:  payload = ASCII AT command, e.g. "AT+INVOKE=1,0,0\r\n"
 *     cmd 0x03 AVAIL:  no payload, then read 2 bytes big-endian length
 *     cmd 0x01 READ:   len = chunk size (<=250), then read that many bytes
 *   Module replies with "\r{...json...}\n" frames (AT protocol).
 *
 * No Arduino dependency; runs on Zephyr i2c_dt.
 */
#include "sscma_i2c.h"

#include <zephyr/kernel.h>
#include <string.h>

#define SSCMA_FEATURE_TRANSPORT 0x10
#define SSCMA_CMD_READ          0x01
#define SSCMA_CMD_WRITE         0x02
#define SSCMA_CMD_AVAILABLE     0x03

#define SSCMA_WAIT_MS           2   /* matches Arduino wait_delay default */

static int xfer_cmd(const struct i2c_dt_spec *bus, uint8_t cmd,
		    const uint8_t *payload, uint16_t len)
{
	/* [0x10, cmd, len_hi, len_lo, payload..., 0x00, 0x00] */
	uint8_t frame[4 + SSCMA_MAX_PL + 2];
	/* READ puts the requested size in the header, with no outbound data. */
	size_t tx_len = payload ? len : 0;

	if (len > SSCMA_MAX_PL) {
		return -EINVAL;
	}

	frame[0] = SSCMA_FEATURE_TRANSPORT;
	frame[1] = cmd;
	frame[2] = (uint8_t)(len >> 8);
	frame[3] = (uint8_t)(len & 0xFF);
	if (tx_len) {
		memcpy(&frame[4], payload, tx_len);
	}
	frame[4 + tx_len] = 0; /* checksum unused by firmware */
	frame[5 + tx_len] = 0;

	k_msleep(SSCMA_WAIT_MS);
	return i2c_write_dt(bus, frame, tx_len + 6);
}

int sscma_write(const struct i2c_dt_spec *bus, const char *data, int length)
{
	int sent = 0;

	while (sent < length) {
		uint16_t chunk = (uint16_t)((length - sent) > SSCMA_MAX_PL ?
					    SSCMA_MAX_PL : (length - sent));
		int ret = xfer_cmd(bus, SSCMA_CMD_WRITE,
				   (const uint8_t *)data + sent, chunk);

		if (ret < 0) {
			return ret;
		}
		sent += chunk;
	}

	return sent;
}

int sscma_available(const struct i2c_dt_spec *bus)
{
	uint8_t len_buf[2] = {0};
	int ret;

	ret = xfer_cmd(bus, SSCMA_CMD_AVAILABLE, NULL, 0);
	if (ret < 0) {
		return ret;
	}

	k_msleep(SSCMA_WAIT_MS);
	ret = i2c_read_dt(bus, len_buf, sizeof(len_buf));
	if (ret < 0) {
		return ret;
	}

	return ((int)len_buf[0] << 8) | len_buf[1];
}

int sscma_read(const struct i2c_dt_spec *bus, char *data, int length)
{
	int got = 0;

	while (got < length) {
		uint16_t chunk = (uint16_t)((length - got) > SSCMA_MAX_PL ?
					    SSCMA_MAX_PL : (length - got));
		int ret = xfer_cmd(bus, SSCMA_CMD_READ, NULL, chunk);

		if (ret < 0) {
			return ret;
		}

		k_msleep(SSCMA_WAIT_MS);
		ret = i2c_read_dt(bus, (uint8_t *)data + got, chunk);
		if (ret < 0) {
			return ret;
		}
		got += chunk;
	}

	return got;
}
