/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#define LR24_MAX_PACKET 511
#define LR24_FREQUENCY_HZ 2445000000U

/* Single transfer worker. Enable power and release RESET before open.
 * Close before releasing the rail. Calls return 0 or negative errno,
 * except recv returns packet size or -ETIMEDOUT on an empty window.
 */
struct lr24_fault {
	uint16_t errors;
	uint32_t irq;
};

enum lr24_mode {
	LR24_DISCOVERY, LR24_260, LR24_650, LR24_1300, LR24_2600
};
int lr24_open(void);
int lr24_irq_seen(void);
int lr24_stream(int enable);
int lr24_rx_recover(void);
int lr24_set_mode(enum lr24_mode mode);
int lr24_set_data_mode(enum lr24_mode mode, int uncoded);
struct lr24_fault lr24_last_fault(void);
void lr24_close(void);
int lr24_tx_begin(const uint8_t *data, size_t len);
int lr24_tx_end(void);
int lr24_tx_next(const uint8_t *data, size_t len, uint32_t gap_us);
int lr24_send(const uint8_t *data, size_t len);
int lr24_recv(uint8_t *data, size_t capacity, int timeout_ms, int16_t *rssi_dbm);
