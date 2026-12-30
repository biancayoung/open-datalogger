/* SPDX-License-Identifier: Apache-2.0 */
#include "ol_services.h"

#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/ring_buffer.h>

LOG_MODULE_REGISTER(ol_serial, LOG_LEVEL_INF);

static const struct device *uart = DEVICE_DT_GET(DT_CHOSEN(zephyr_console));
static K_MUTEX_DEFINE(tx_mutex);
RING_BUF_DECLARE(rx_ring, 4096);
static struct k_work rx_work;
static int (*handler)(const struct olp_frame *request, bool from_ble);
static struct k_work_q work_queue;
static K_THREAD_STACK_DEFINE(work_stack, 6144);
static uint8_t local[OLP_MAX_FRAME];
/* frame.payload aliases this scratch buffer; handlers must not retain it. */

static void process_serial(struct k_work *work)
{
	struct olp_frame frame;
	uint32_t available;
	uint32_t length;

	ARG_UNUSED(work);
	for (;;) {
		/* The ring has an ISR producer and this single consumer. */
		available = ring_buf_size_get(&rx_ring);
		if (!available) {
			break;
		}
		length = MIN(available, sizeof(local));
		if (ring_buf_peek(&rx_ring, local, length) != length) {
			break;
		}
		int consumed = olp_parse(local, length, &frame);

		if (consumed < 0) {
			ring_buf_consume(&rx_ring, 1);
			continue;
		}
		if (!consumed) {
			break;
		}
		/* Consume first: a long SD/UART response must not race a new ISR packet.
		 * ring_buf_consume() discards without copying; ring_buf_get() with a NULL
		 * buffer is only a skip when CONFIG_RING_BUFFER is enabled.
		 */
		ring_buf_consume(&rx_ring, consumed);
		if (handler) {
			handler(&frame, false);
		}
	}
}

static void uart_isr(const struct device *dev, void *user_data)
{
	ARG_UNUSED(user_data);
	uart_irq_update(dev);
	if (!uart_irq_rx_ready(dev)) {
		return;
	}
	uint8_t byte;
	while (uart_fifo_read(dev, &byte, 1) == 1) {
		/* Drop on overflow instead of corrupting a partially received packet. */
		(void)ring_buf_put(&rx_ring, &byte, 1);
	}
	k_work_submit_to_queue(&work_queue, &rx_work);
}

int ol_serial_init(int (*command_handler)(const struct olp_frame *request, bool from_ble))
{
	int ret;

	handler = command_handler;
	if (!device_is_ready(uart)) {
		return -ENODEV;
	}
	k_work_queue_init(&work_queue);
	k_work_queue_start(&work_queue, work_stack, K_THREAD_STACK_SIZEOF(work_stack),
			   5, NULL);
	k_work_init(&rx_work, process_serial);
	ret = uart_irq_callback_user_data_set(uart, uart_isr, NULL);
	if (ret) {
		return ret;
	}
	uart_irq_rx_enable(uart);
	LOG_INF("Binary OLP link active on UART console at 115200");
	/* printk is routed through deferred logging; keep this text-only banner on
	 * the UART directly because prj.conf deliberately disables its log backend.
	 */
	static const char banner[] =
		"\r\n[FWID] code=" OL_APP_CODE " version=" OL_APP_VERSION
		" board=xiao_nrf54lm20a features=" OL_APP_FEATURES " led=yellow\r\n";
	for (size_t i = 0; i < sizeof(banner) - 1; ++i) {
		uart_poll_out(uart, banner[i]);
	}
	return 0;
}

int ol_serial_send(uint8_t type, uint16_t sequence, const uint8_t *payload,
		   size_t length)
{
	uint8_t frame[OLP_MAX_FRAME];

	length = olp_encode(type, sequence, payload, length, frame, sizeof(frame));
	if (!length) {
		return -EMSGSIZE;
	}
	k_mutex_lock(&tx_mutex, K_FOREVER);
	for (size_t i = 0; i < length; i++) {
		uart_poll_out(uart, frame[i]);
	}
	k_mutex_unlock(&tx_mutex);
	return 0;
}
