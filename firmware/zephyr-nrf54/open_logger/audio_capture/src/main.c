/* SPDX-License-Identifier: Apache-2.0 */
#include "olp.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <zephyr/audio/dmic.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/crc.h>

#define CAPTURE_VERSION "0.1.0"
#define MIC_RATE 16000u
#define MIC_BLOCK_BYTES (MIC_RATE / 10u * 2u)
#define MIC_BLOCKS 10
#define MIC_SLAB_BLOCKS (MIC_BLOCKS + 2)
#define AUDIO_CHUNK_BYTES 512u

#define OLP_AUDIO_CAPTURE 0x20
#define OLP_AUDIO_META 0xa0
#define OLP_AUDIO_DATA 0xa1

K_MEM_SLAB_DEFINE_STATIC(mic_slab, MIC_BLOCK_BYTES, MIC_SLAB_BLOCKS, 4);

static const struct device *dmic = DEVICE_DT_GET(DT_ALIAS(dmic0));
static const struct device *uart = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));
static void *blocks[MIC_BLOCKS];
static uint8_t rx_buffer[OLP_MAX_FRAME];
static size_t rx_length;

static int send_frame(uint8_t type, uint16_t sequence, const uint8_t *payload,
		      size_t length)
{
	uint8_t frame[OLP_MAX_FRAME];

	length = olp_encode(type, sequence, payload, length, frame, sizeof(frame));
	if (!length) {
		return -EMSGSIZE;
	}
	for (size_t i = 0; i < length; ++i) {
		uart_poll_out(uart, frame[i]);
	}
	return 0;
}

static void send_error(uint16_t sequence, uint8_t error)
{
	(void)send_frame(OLP_ERROR, sequence, &error, sizeof(error));
}

static void free_blocks(void)
{
	for (size_t i = 0; i < MIC_BLOCKS; ++i) {
		if (blocks[i]) {
			k_mem_slab_free(&mic_slab, blocks[i]);
			blocks[i] = NULL;
		}
	}
}

static int configure_microphone(void)
{
	struct pcm_stream_cfg stream = {
		.pcm_rate = MIC_RATE,
		.pcm_width = 16,
		.block_size = MIC_BLOCK_BYTES,
		.mem_slab = &mic_slab,
	};
	struct dmic_cfg cfg = {
		.io = {
			.min_pdm_clk_freq = 1000000,
			.max_pdm_clk_freq = 3500000,
			.min_pdm_clk_dc = 40,
			.max_pdm_clk_dc = 60,
		},
		.streams = &stream,
		.channel = {
			.req_num_streams = 1,
			.req_num_chan = 1,
			.req_chan_map_lo = dmic_build_channel_map(0, 0, PDM_CHAN_LEFT),
		},
	};

	return dmic_configure(dmic, &cfg);
}

static void capture_audio(uint16_t sequence)
{
	uint8_t metadata[20];
	uint8_t chunk[4 + AUDIO_CHUNK_BYTES];
	uint32_t crc = 0;
	uint32_t started;
	uint32_t elapsed;
	int ret;

	free_blocks();
	ret = configure_microphone();
	if (!ret) {
		ret = dmic_trigger(dmic, DMIC_TRIGGER_START);
	}
	if (ret) {
		send_error(sequence, OLP_ERR_IO);
		return;
	}

	started = k_uptime_get_32();
	for (size_t i = 0; i < MIC_BLOCKS; ++i) {
		size_t size = 0;

		ret = dmic_read(dmic, 0, &blocks[i], &size, 2000);
		if (ret) {
			blocks[i] = NULL;
			break;
		}
		if (size != MIC_BLOCK_BYTES) {
			ret = -EIO;
			break;
		}
	}
	elapsed = k_uptime_get_32() - started;
	{
		int stop_ret = dmic_trigger(dmic, DMIC_TRIGGER_STOP);

		if (!ret) {
			ret = stop_ret;
		}
	}
	if (ret) {
		free_blocks();
		send_error(sequence, OLP_ERR_INCOMPLETE);
		return;
	}

	for (size_t i = 0; i < MIC_BLOCKS; ++i) {
		crc = crc32_ieee_update(crc, blocks[i], MIC_BLOCK_BYTES);
	}
	olp_put_le32(metadata, MIC_RATE);
	metadata[4] = 16;
	metadata[5] = 0;
	metadata[6] = 1;
	metadata[7] = 0;
	olp_put_le32(metadata + 8, MIC_RATE * 2u);
	olp_put_le32(metadata + 12, elapsed);
	olp_put_le32(metadata + 16, crc);
	if (send_frame(OLP_AUDIO_META, sequence, metadata, sizeof(metadata))) {
		free_blocks();
		return;
	}

	for (size_t offset = 0; offset < MIC_RATE * 2u; offset += AUDIO_CHUNK_BYTES) {
		size_t block_index = offset / MIC_BLOCK_BYTES;
		size_t block_offset = offset % MIC_BLOCK_BYTES;

		olp_put_le32(chunk, offset);
		memcpy(chunk + 4, (const uint8_t *)blocks[block_index] + block_offset,
		       AUDIO_CHUNK_BYTES);
		if (send_frame(OLP_AUDIO_DATA, sequence, chunk, sizeof(chunk))) {
			free_blocks();
			return;
		}
	}
	olp_put_le32(chunk, MIC_RATE * 2u);
	(void)send_frame(OLP_ACK, sequence, chunk, sizeof(uint32_t));
	free_blocks();
}

static void send_info(uint16_t sequence)
{
	static const char info[] =
		"code=OPEN_LOGGER_AUDIO_CAPTURE version=" CAPTURE_VERSION
		" board=xiao_nrf54lm20a format=16000Hz,16bit,mono,1000ms";

	(void)send_frame(OLP_INFO, sequence, (const uint8_t *)info, sizeof(info) - 1);
}

static void handle_frame(const struct olp_frame *frame)
{
	switch (frame->type) {
	case OLP_PING:
		(void)send_frame(OLP_PONG, frame->sequence, frame->payload, frame->length);
		break;
	case OLP_GET_INFO:
		send_info(frame->sequence);
		break;
	case OLP_AUDIO_CAPTURE:
		if (frame->length) {
			send_error(frame->sequence, OLP_ERR_BAD_ARGUMENT);
		} else {
			capture_audio(frame->sequence);
		}
		break;
	default:
		send_error(frame->sequence, OLP_ERR_UNSUPPORTED);
		break;
	}
}

int main(void)
{
	static const char banner[] =
		"\r\n[FWID] code=OPEN_LOGGER_AUDIO_CAPTURE version=" CAPTURE_VERSION
		" board=xiao_nrf54lm20a format=16000Hz,16bit,mono,1000ms\r\n";

	if (!device_is_ready(uart)) {
		return -ENODEV;
	}
	for (size_t i = 0; i < sizeof(banner) - 1; ++i) {
		uart_poll_out(uart, banner[i]);
	}
	if (!device_is_ready(dmic)) {
		static const char error[] = "[FWID] microphone initialization failed\r\n";

		for (size_t i = 0; i < sizeof(error) - 1; ++i) {
			uart_poll_out(uart, error[i]);
		}
		return -ENODEV;
	}

	for (;;) {
		uint8_t byte;

		while (uart_poll_in(uart, &byte) == 0) {
			int consumed;
			struct olp_frame frame;

			if (rx_length == sizeof(rx_buffer)) {
				rx_length = 0;
			}
			rx_buffer[rx_length++] = byte;
			consumed = olp_parse(rx_buffer, rx_length, &frame);
			if (consumed < 0) {
				memmove(rx_buffer, rx_buffer + 1, --rx_length);
				continue;
			}
			if (!consumed) {
				continue;
			}
			handle_frame(&frame);
			rx_length -= consumed;
			memmove(rx_buffer, rx_buffer + consumed, rx_length);
		}
		k_msleep(1);
	}
}
