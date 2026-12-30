/* SPDX-License-Identifier: Apache-2.0 */
/* Wio-LR2021 (U13), HF port -> L2 -> ANT3. The sync worker is the sole
 * caller. control.c owns the power rail and active-low reset pin.
 */
#include "lr24_radio.h"

#include <errno.h>
#include <string.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "lr20xx_hal.h"
#include "lr20xx_radio_common.h"
#include "lr20xx_radio_fifo.h"
#include "lr20xx_radio_lora.h"
#include "lr20xx_system.h"
#include "lr20xx_regmem.h"
#include "lr20xx_radio_flrc.h"

LOG_MODULE_REGISTER(ol_lr24, LOG_LEVEL_INF);

#define BOARD DT_NODELABEL(open_datalogger)
#define TCXO_START_TICKS (5U * 32000U) /* SetTcxoMode uses 32 MHz ticks */
#define TX_TIMEOUT_MS 350
#define BUSY_TIMEOUT_MS 120
#define BAD_RX (LR20XX_SYSTEM_IRQ_CRC_ERROR | LR20XX_SYSTEM_IRQ_LEN_ERROR | \
		LR20XX_SYSTEM_IRQ_LORA_HEADER_ERROR)
#define BAD_RADIO (LR20XX_SYSTEM_IRQ_CMD_ERROR | LR20XX_SYSTEM_IRQ_ERROR | \
		   LR20XX_SYSTEM_IRQ_PA_OVP_OCP | LR20XX_SYSTEM_IRQ_POWER_SUPPLY_LOW)
#define EVENTS (LR20XX_SYSTEM_IRQ_TX_DONE | LR20XX_SYSTEM_IRQ_RX_DONE | \
		LR20XX_SYSTEM_IRQ_TIMEOUT | BAD_RX | BAD_RADIO)

static const struct spi_dt_spec radio = SPI_DT_SPEC_GET(DT_NODELABEL(lora_probe),
						       SPI_WORD_SET(8) | SPI_TRANSFER_MSB);
static const struct gpio_dt_spec busy = GPIO_DT_SPEC_GET(BOARD, lora_busy_gpios);
static const struct gpio_dt_spec irq = GPIO_DT_SPEC_GET(BOARD, lora_irq_gpios);
/* The ISR only wakes the transfer worker. SPI and IRQ clearing stay in
 * thread context, with status polling as a guard against a missed edge. */
static K_SEM_DEFINE(irq_signal, 0, 1);
static struct gpio_callback irq_cb;
static bool irq_enabled, irq_seen, streaming, armed;
static bool opened;

static void signal_radio(const struct device *port, struct gpio_callback *cb, gpio_port_pins_t pins)
{
	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);
	k_sem_give(&irq_signal);
}

static void start_irq(void)
{
	k_sem_reset(&irq_signal);
	gpio_init_callback(&irq_cb, signal_radio, BIT(irq.pin));
	int ret = gpio_add_callback(irq.port, &irq_cb);
	if (!ret) {
		ret = gpio_pin_interrupt_configure_dt(&irq, GPIO_INT_EDGE_TO_ACTIVE);
		if (ret) gpio_remove_callback(irq.port, &irq_cb);
	}
	irq_enabled = !ret;
	if (ret) LOG_WRN("DIO8 IRQ unavailable (%d), polling", ret);
}

int lr24_irq_seen(void)
{
	return irq_seen;
}

static int io_error;
static struct lr24_fault fault;

struct lr24_fault lr24_last_fault(void)
{
	return fault;
}

/* One contiguous EasyDMA transfer per NSS assertion, including FIFO headers. */
static uint8_t tx[LR24_MAX_PACKET + 8];
static uint8_t rx[sizeof(tx)];

static int ready(void)
{
	int64_t deadline = k_uptime_get() + BUSY_TIMEOUT_MS;
	unsigned int spins = 0;

	for (;;) {
		int level = gpio_pin_get_dt(&busy);

		if (level <= 0) {
			return level;
		}
		if (k_uptime_get() >= deadline) {
			return -ETIMEDOUT;
		}
		if (spins++ < 4) k_busy_wait(4);
		else k_usleep(50);
	}
}

static lr20xx_hal_status_t transfer(size_t len)
{
	const struct spi_buf t = { .buf = tx, .len = len };
	const struct spi_buf r = { .buf = rx, .len = len };
	const struct spi_buf_set ts = { .buffers = &t, .count = 1 };
	const struct spi_buf_set rs = { .buffers = &r, .count = 1 };

	io_error = ready();
	if (!io_error) {
		io_error = spi_transceive_dt(&radio, &ts, &rs);
		/* Allow BUSY to assert after the rising NSS edge. */
		k_busy_wait(5);
	}
	return io_error ? LR20XX_HAL_STATUS_ERROR : LR20XX_HAL_STATUS_OK;
}

lr20xx_hal_status_t lr20xx_hal_write(const void *ctx, const uint8_t *cmd, uint16_t n,
				    const uint8_t *data, uint16_t len)
{
	ARG_UNUSED(ctx);
	if ((size_t)n + len > sizeof(tx) || !cmd || !n || (len && !data)) {
		io_error = -EINVAL;
		return LR20XX_HAL_STATUS_ERROR;
	}
	memcpy(tx, cmd, n);
	if (len) {
		memcpy(tx + n, data, len);
	}
	return transfer(n + len);
}

static lr20xx_hal_status_t read_data(const uint8_t *cmd, size_t prefix,
				     uint8_t *data, size_t len)
{
	if (!data || !len || prefix + len > sizeof(tx)) {
		io_error = -EINVAL;
		return LR20XX_HAL_STATUS_ERROR;
	}
	memset(tx, 0, prefix + len);
	if (cmd) {
		memcpy(tx, cmd, prefix);
	}
	if (transfer(prefix + len) != LR20XX_HAL_STATUS_OK) {
		return LR20XX_HAL_STATUS_ERROR;
	}
	memcpy(data, rx + prefix, len);
	return LR20XX_HAL_STATUS_OK;
}

lr20xx_hal_status_t lr20xx_hal_read(const void *ctx, const uint8_t *cmd, uint16_t n,
				   uint8_t *data, uint16_t len)
{
	/* Two distinct NSS windows. The second begins with STAT1 + STAT2. */
	if (lr20xx_hal_write(ctx, cmd, n, NULL, 0) != LR20XX_HAL_STATUS_OK ||
	    read_data(NULL, 2, data, len) != LR20XX_HAL_STATUS_OK) {
		return LR20XX_HAL_STATUS_ERROR;
	}
	if (((rx[0] >> 1) & 7) != LR20XX_SYSTEM_CMD_STATUS_DATA) {
		io_error = -EPROTO;
		return LR20XX_HAL_STATUS_ERROR;
	}
	return LR20XX_HAL_STATUS_OK;
}

lr20xx_hal_status_t lr20xx_hal_direct_read(const void *ctx, uint8_t *data, uint16_t len)
{
	ARG_UNUSED(ctx);
	return read_data(NULL, 0, data, len);
}

lr20xx_hal_status_t lr20xx_hal_direct_read_fifo(const void *ctx, const uint8_t *cmd,
					       uint16_t n, uint8_t *data, uint16_t len)
{
	ARG_UNUSED(ctx);
	/* ReadRxFifo returns bytes immediately after its opcode under one NSS. */
	return read_data(cmd, n, data, len);
}

/* The logger only uses powered standby. Reset and sleep are not owned here. */
lr20xx_hal_status_t lr20xx_hal_reset(const void *ctx)
{
	ARG_UNUSED(ctx);
	return LR20XX_HAL_STATUS_ERROR;
}

lr20xx_hal_status_t lr20xx_hal_wakeup(const void *ctx)
{
	ARG_UNUSED(ctx);
	return LR20XX_HAL_STATUS_ERROR;
}

#define CHECK(call) do { \
	if ((call) != LR20XX_STATUS_OK) { \
		LOG_ERR("LR2021 command failed at line %d (%d)", __LINE__, io_error); \
		return io_error ? io_error : -EIO; \
	} \
} while (0)

static enum lr24_mode current_mode;
static uint16_t cached_len;
static int64_t tx_deadline;
static const lr20xx_radio_lora_mod_params_t discovery = {
	.sf = LR20XX_RADIO_LORA_SF9,
	.bw = LR20XX_RADIO_LORA_BW_500,
	.cr = LR20XX_RADIO_LORA_CR_4_5,
	.ppm = LR20XX_RADIO_LORA_NO_PPM,
};

static int packet_params(uint16_t length)
{
	if (current_mode != LR24_DISCOVERY) {
		if (length == cached_len) return 0;
		const lr20xx_radio_flrc_pkt_params_t flrc = {
			.preamble_len = LR20XX_RADIO_FLRC_PREAMBLE_LEN_32_BITS,
			.sync_word_len = LR20XX_RADIO_FLRC_SYNCWORD_LENGTH_4_BYTES,
			.tx_syncword = LR20XX_RADIO_FLRC_TX_SYNCWORD_1,
			.match_sync_word = LR20XX_RADIO_FLRC_RX_MATCH_SYNCWORD_1,
			.header_type = LR20XX_RADIO_FLRC_PKT_VAR_LEN,
			.pld_len_in_bytes = length,
			.crc_type = LR20XX_RADIO_FLRC_CRC_3_BYTES,
		};

		CHECK(lr20xx_radio_flrc_set_pkt_params(&radio, &flrc));
		cached_len = length;
		return 0;
	}
	if (length > 255) {
		return -EMSGSIZE;
	}
	const lr20xx_radio_lora_pkt_params_t params = {
		.preamble_len_in_symb = 16,
		.pkt_mode = LR20XX_RADIO_LORA_PKT_EXPLICIT,
		.pld_len_in_bytes = length,
		.crc = LR20XX_RADIO_LORA_CRC_ENABLED,
		.iq = LR20XX_RADIO_LORA_IQ_STANDARD,
	};

	CHECK(lr20xx_radio_lora_set_packet_params(&radio, &params));
	return 0;
}

static int check_errors(void)
{
	lr20xx_system_errors_t errors;
	lr20xx_system_irq_mask_t flags;

	CHECK(lr20xx_system_get_errors(&radio, &errors));
	CHECK(lr20xx_system_get_status(&radio, NULL, NULL, &flags));
	if (errors || (flags & BAD_RADIO)) {
		fault = (struct lr24_fault){ .errors = errors, .irq = flags };
		LOG_ERR("LR2021 error=0x%x irq=0x%x", errors, flags);
		if (flags & (LR20XX_SYSTEM_IRQ_POWER_SUPPLY_LOW | LR20XX_SYSTEM_IRQ_PA_OVP_OCP)) {
			return -EACCES;
		}
		return (errors & LR20XX_SYSTEM_ERRORS_HF_XOSC_START_MASK) ? -ENXIO : -EIO;
	}
	return 0;
}

/* Requests, ACKs and retries rendezvous on 260 kbps. The rate in a
 * window request only applies to the ensuing data burst. */
int lr24_set_mode(enum lr24_mode mode)
{
	return lr24_set_data_mode(mode, 0);
}

int lr24_set_data_mode(enum lr24_mode mode, int uncoded)
{
	static const lr20xx_radio_flrc_br_bw_t bandwidths[] = {
		[LR24_260] = LR20XX_RADIO_FLRC_BR_0_260_BW_0_307,
		[LR24_650] = LR20XX_RADIO_FLRC_BR_0_650_BW_0_740,
		[LR24_1300] = LR20XX_RADIO_FLRC_BR_1_300_BW_1_333,
		[LR24_2600] = LR20XX_RADIO_FLRC_BR_2_600_BW_2_666,
	};
	static const uint8_t word[4] = {0x2d, 0xd4, 0xb6, 0x79};
	lr20xx_radio_common_pkt_type_t expected = mode == LR24_DISCOVERY ?
		LR20XX_RADIO_COMMON_PKT_TYPE_LORA : LR20XX_RADIO_COMMON_PKT_TYPE_FLRC;
	lr20xx_radio_common_pkt_type_t type;

	if (!opened || (unsigned int)mode > LR24_2600) {
		return -EINVAL;
	}
	if (uncoded && mode != LR24_2600) return -EINVAL;
	if (current_mode == mode) return 0;
	cached_len = 0;
	CHECK(lr20xx_system_set_standby_mode(&radio, LR20XX_SYSTEM_STANDBY_MODE_XOSC));
	CHECK(lr20xx_system_clear_irq_status(&radio, LR20XX_SYSTEM_IRQ_ALL_MASK));
	/* Keep the PLL ready within a high-rate train only. Restore XOSC
	 * before returning to control packets or LoRa discovery. */
	if (current_mode == LR24_2600 || mode == LR24_2600) {
		CHECK(lr20xx_radio_common_set_rx_tx_fallback_mode(&radio, mode == LR24_2600 ?
				LR20XX_RADIO_FALLBACK_FS : LR20XX_RADIO_FALLBACK_STDBY_XOSC));
	}
	bool switch_modem = current_mode == LR24_DISCOVERY || mode == LR24_DISCOVERY;

	if (switch_modem) {
		CHECK(lr20xx_radio_common_set_pkt_type(&radio, expected));
		CHECK(lr20xx_radio_common_set_rf_freq(&radio, LR24_FREQUENCY_HZ));
	}
	if (mode == LR24_DISCOVERY) {
		CHECK(lr20xx_radio_lora_set_modulation_params(&radio, &discovery));
		CHECK(lr20xx_radio_lora_set_syncword(&radio,
			LR20XX_RADIO_LORA_SYNCWORD_LORAWAN_PRIVATE_NETWORK));
	} else {
		const lr20xx_radio_flrc_mod_params_t mod = {
			.br_bw = bandwidths[mode],
			.cr = uncoded ? LR20XX_RADIO_FLRC_CR_NONE : LR20XX_RADIO_FLRC_CR_3_4,
			.shape = LR20XX_RADIO_FLRC_PULSE_SHAPE_BT_1,
		};
		CHECK(lr20xx_radio_flrc_set_modulation_params(&radio, &mod));
		if (switch_modem) {
			CHECK(lr20xx_radio_flrc_set_syncword(&radio, 1, word));
		}
	}
	CHECK(lr20xx_radio_common_get_pkt_type(&radio, &type));
	if (type != expected) {
		return -EPROTO;
	}
	int ret = check_errors();

	if (!ret) {
		current_mode = mode;
	}
	return ret;
}

/* Semtech DS.LR20xx rev 2.2, 5.3.3, tables 5-2 and 5-3. Configure
 * after CalibFe and verify the new regions before the first packet.
 * No FIFO thresholds or warm sleep are used by this firmware. */
static int extended_fifos(void)
{
	static const struct { uint32_t addr, value; } map[] = {
		{0x00f3002c, 0x00804000}, {0x00f30034, 0x000003fc},
		{0x00f30028, 0x00804400}, {0x00f30030, 0x000003e8},
	};

	for (size_t i = 0; i < ARRAY_SIZE(map); i++) {
		uint32_t actual;

		CHECK(lr20xx_regmem_write_regmem32(&radio, map[i].addr, &map[i].value, 1));

		CHECK(lr20xx_regmem_read_regmem32(&radio, map[i].addr, &actual, 1));
		/* This LR2021 reports the TX base as 0x4000 for RAM address
		 * 0x804000. Check the RAM offset without the 0x800000 prefix,
		 * and the size fields in bits 9:2 per datasheet table 5-3. */
		uint32_t mask = (i & 1) ? 0x3fc : 0x7ffffc;
		if ((actual & mask) != (map[i].value & mask)) {

			return -EIO;
		}

	}
	CHECK(lr20xx_radio_fifo_clear_rx(&radio));
	CHECK(lr20xx_radio_fifo_clear_tx(&radio));
	return check_errors();
}

static int configure(void)
{
	const lr20xx_radio_common_front_end_calibration_value_t calibration = {
		.rx_path = LR20XX_RADIO_COMMON_RX_PATH_HF,
		.frequency_in_hertz = LR24_FREQUENCY_HZ,
	};
	/* Semtech HF PA table for 0 dBm, 2445 MHz. 4 is a calibrated
	 * half-dBm command value, not a request for 4 dBm at the connector.
	 */
	const lr20xx_radio_common_pa_cfg_t pa = {
		.pa_sel = LR20XX_RADIO_COMMON_PA_SEL_HF,
		.pa_lf_mode = LR20XX_RADIO_COMMON_PA_LF_MODE_FSM,
		.pa_lf_duty_cycle = 6, .pa_lf_slices = 7, .pa_hf_duty_cycle = 30,
	};
	lr20xx_system_version_t version;
	lr20xx_radio_common_pkt_type_t type;

	/* The first command must verify the SPI link before configuring RF. */
	CHECK(lr20xx_system_get_version(&radio, &version));
	if ((!version.major && !version.minor) || (version.major == 255 && version.minor == 255)) {
		return -ENODEV;
	}
	CHECK(lr20xx_system_set_standby_mode(&radio, LR20XX_SYSTEM_STANDBY_MODE_RC));
	CHECK(lr20xx_system_clear_errors(&radio));
	CHECK(lr20xx_system_clear_irq_status(&radio, LR20XX_SYSTEM_IRQ_ALL_MASK));
	CHECK(lr20xx_system_set_reg_mode(&radio, LR20XX_SYSTEM_REG_MODE_LDO));
	CHECK(lr20xx_system_cfg_lfclk(&radio, LR20XX_SYSTEM_LFCLK_RC));
	CHECK(lr20xx_system_set_tcxo_mode(&radio, LR20XX_SYSTEM_TCXO_CTRL_3_0V, TCXO_START_TICKS));
	CHECK(lr20xx_system_calibrate(&radio, LR20XX_SYSTEM_CALIB_HF_RC_MASK |
				      LR20XX_SYSTEM_CALIB_PLL_MASK | LR20XX_SYSTEM_CALIB_AAF_MASK));
	CHECK(lr20xx_radio_common_calibrate_front_end_helper(&radio, &calibration, 1));
	CHECK(lr20xx_system_set_standby_mode(&radio, LR20XX_SYSTEM_STANDBY_MODE_XOSC));
	int ret = check_errors();
	if (ret) {
		return ret;
	}
	/* Switchless Wio module. Keep XOSC running between short ACK windows. */
	CHECK(lr20xx_system_set_dio_function(&radio, LR20XX_SYSTEM_DIO_8,
			LR20XX_SYSTEM_DIO_FUNC_IRQ, LR20XX_SYSTEM_DIO_DRIVE_PULL_UP));
	CHECK(lr20xx_system_set_dio_irq_cfg(&radio, LR20XX_SYSTEM_DIO_8, EVENTS));
	CHECK(lr20xx_radio_common_set_rx_tx_fallback_mode(&radio, LR20XX_RADIO_FALLBACK_STDBY_XOSC));
	CHECK(lr20xx_radio_common_set_pkt_type(&radio, LR20XX_RADIO_COMMON_PKT_TYPE_LORA));
	CHECK(lr20xx_radio_common_set_rf_freq(&radio, LR24_FREQUENCY_HZ));
	CHECK(lr20xx_radio_common_set_rx_path(&radio, LR20XX_RADIO_COMMON_RX_PATH_HF,
						LR20XX_RADIO_COMMON_RX_PATH_BOOST_MODE_7));
	CHECK(lr20xx_radio_common_set_pa_cfg(&radio, &pa));
	CHECK(lr20xx_radio_common_set_tx_params(&radio, 4, LR20XX_RADIO_COMMON_RAMP_48_US));
	CHECK(lr20xx_radio_lora_set_modulation_params(&radio, &discovery));
	CHECK(lr20xx_radio_lora_set_syncword(&radio, LR20XX_RADIO_LORA_SYNCWORD_LORAWAN_PRIVATE_NETWORK));
	CHECK(lr20xx_radio_common_get_pkt_type(&radio, &type));
	if (type != LR20XX_RADIO_COMMON_PKT_TYPE_LORA) {
		return -EPROTO;
	}
	return check_errors();
}

int lr24_open(void)
{
	if (opened) {
		return -EALREADY;
	}
	if (!spi_is_ready_dt(&radio) || !gpio_is_ready_dt(&busy) || !gpio_is_ready_dt(&irq)) {
		return -ENODEV;
	}
	irq_seen = false;
	fault = (struct lr24_fault){0};
	int ret = gpio_pin_configure_dt(&busy, GPIO_INPUT);
	if (!ret) {
		ret = gpio_pin_configure_dt(&irq, GPIO_INPUT);
	}
	if (!ret) {
		k_msleep(5);
		current_mode = LR24_DISCOVERY;
		cached_len = 0;
		ret = configure();
		if (!ret) {
			ret = extended_fifos();
		}
	}
	if (ret) {
		(void)gpio_pin_configure_dt(&busy, GPIO_DISCONNECTED);
		(void)gpio_pin_configure_dt(&irq, GPIO_DISCONNECTED);
		return ret;
	}
	streaming = armed = false;
	start_irq();
	opened = true;
	return 0;
}

void lr24_close(void)
{
	if (opened) {
		if (irq_enabled) {
			(void)gpio_pin_interrupt_configure_dt(&irq, GPIO_INT_DISABLE);
			gpio_remove_callback(irq.port, &irq_cb);
			irq_enabled = false;
		}
		streaming = armed = false;
		(void)lr20xx_system_set_standby_mode(&radio, LR20XX_SYSTEM_STANDBY_MODE_RC);
		(void)ready();
		(void)gpio_pin_configure_dt(&busy, GPIO_DISCONNECTED);
		(void)gpio_pin_configure_dt(&irq, GPIO_DISCONNECTED);
		opened = false;
	}
}

static int wait_done(lr20xx_system_irq_mask_t wanted, int64_t deadline)
{
	const int interval = current_mode == LR24_DISCOVERY ? 4 : 1;
	int64_t next_check = k_uptime_get() + interval;
	bool extended = false;
	bool edge = false;

	for (;;) {
		int64_t now = k_uptime_get();
		int level = gpio_pin_get_dt(&irq);

		if (level < 0) {
			return level;
		}
		if (edge || level || now >= next_check || now >= deadline) {
			lr20xx_system_irq_mask_t flags;

			CHECK(lr20xx_system_get_status(&radio, NULL, NULL, &flags));
			if (flags & BAD_RADIO) {
				int ret = check_errors();

				return ret ? ret : -EIO;
			}
			if (flags & BAD_RX) {

				return -EBADMSG;
			}
			if (flags & wanted) {
				if (edge && wanted == LR20XX_SYSTEM_IRQ_TX_DONE) irq_seen = true;
				return 0;
			}
			if (flags & LR20XX_SYSTEM_IRQ_TIMEOUT) return -ETIMEDOUT;
			if (now >= deadline) {
				/* A discovery packet may straddle two listen windows. */
				if (!extended && current_mode == LR24_DISCOVERY &&
				    wanted == LR20XX_SYSTEM_IRQ_RX_DONE &&
				    (flags & (LR20XX_SYSTEM_IRQ_SYNC_WORD_HEADER_VALID |
					      LR20XX_SYSTEM_IRQ_PREAMBLE_DETECTED))) {
					extended = true;
					deadline = now + 180;
				} else {
					return -ETIMEDOUT;
				}
			}
			next_check = now + interval;
		}
		if (irq_enabled) {
			edge = !k_sem_take(&irq_signal, K_MSEC(interval));
		} else {
			k_usleep(current_mode != LR24_DISCOVERY ? 90 : 300);
		}
	}
}

static int standby(int result)
{
	/* Explicit standby also handles a host timeout or a bad LoRa header,
	 * both of which can leave single-RX armed on the chip.
	 */
	CHECK(lr20xx_system_set_standby_mode(&radio, LR20XX_SYSTEM_STANDBY_MODE_XOSC));
	CHECK(lr20xx_system_clear_irq_status(&radio, LR20XX_SYSTEM_IRQ_ALL_MASK));
	return result;
}

/* Multiple data packets use continuous RX, independent of the CPU's CCM
 * checks. Only short, explicitly delimited bursts have this flag set.
 * Every exit drains/clears this mode before another request can start. */
int lr24_stream(int enable)
{
	streaming = enable;
	if (!enable && armed) {
		armed = false;
		return standby(0);
	}
	return 0;
}

static int arm_rx(void)
{
	CHECK(lr20xx_radio_fifo_clear_rx(&radio));
	CHECK(lr20xx_system_clear_irq_status(&radio, LR20XX_SYSTEM_IRQ_ALL_MASK));
	if (streaming) {
		CHECK(lr20xx_radio_common_set_rx_with_timeout_in_rtc_step(&radio, 0xffffff));
	} else {
		CHECK(lr20xx_radio_common_set_rx(&radio, 0));
	}
	armed = true;
	return 0;
}

int lr24_rx_recover(void)
{
	if (!streaming || !armed) return 0;
	armed = false;
	int ret = standby(0);
	return ret ? ret : arm_rx();
}

int lr24_tx_begin(const uint8_t *data, size_t len)
{
	if (!opened) {
		return -ENODEV;
	}
	if (!data || !len || len > LR24_MAX_PACKET) {
		return -EINVAL;
	}
	int ret = packet_params(len);
	if (ret) {
		return ret;
	}
	CHECK(lr20xx_radio_fifo_clear_tx(&radio));
	CHECK(lr20xx_radio_fifo_write_tx(&radio, data, len));
	CHECK(lr20xx_system_clear_irq_status(&radio, LR20XX_SYSTEM_IRQ_ALL_MASK));
	CHECK(lr20xx_radio_common_set_tx(&radio, TX_TIMEOUT_MS));
	tx_deadline = k_uptime_get() + TX_TIMEOUT_MS + 5;
	return 0;
}

int lr24_tx_end(void)
{
	int ret = wait_done(LR20XX_SYSTEM_IRQ_TX_DONE, tx_deadline);

	/* TX_DONE returns to the configured fallback state. The next
	 * operation clears IRQs before arming. Keep error recovery explicit. */
	return ret ? standby(ret) : 0;
}

/* Two complete FLRC frames fit in the extended TX FIFO. Load the next
 * frame while the radio consumes the first, without touching its length
 * or IRQs until TX_DONE. Never queue more than one frame ahead. */
int lr24_tx_next(const uint8_t *data, size_t len, uint32_t gap_us)
{
	BUILD_ASSERT(2 * LR24_MAX_PACKET <= 1024);
	if (!opened || current_mode == LR24_DISCOVERY || !data || !len || len > LR24_MAX_PACKET) {
		(void)lr24_tx_end();
		return -EINVAL;
	}
	if (lr20xx_radio_fifo_write_tx(&radio, data, len) != LR20XX_STATUS_OK) {
		int err = io_error ? io_error : -EIO;
		(void)lr24_tx_end();
		return err;
	}
	int ret = lr24_tx_end();
	if (ret) return ret;
	if (gap_us) k_usleep(gap_us);
	ret = packet_params(len);
	if (ret) return ret;
	CHECK(lr20xx_system_clear_irq_status(&radio, LR20XX_SYSTEM_IRQ_ALL_MASK));
	CHECK(lr20xx_radio_common_set_tx(&radio, TX_TIMEOUT_MS));
	tx_deadline = k_uptime_get() + TX_TIMEOUT_MS + 5;
	return 0;
}

int lr24_send(const uint8_t *data, size_t len)
{
	int ret = lr24_tx_begin(data, len);

	return ret ? ret : lr24_tx_end();
}

static int read_packet(uint8_t *data, size_t capacity, int16_t *rssi_dbm)
{
	lr20xx_radio_lora_packet_status_t status;
	uint16_t len;

	if (current_mode != LR24_DISCOVERY) {
		lr20xx_radio_flrc_pkt_status_t flrc;

		CHECK(lr20xx_radio_flrc_get_pkt_status(&radio, &flrc));
		len = flrc.packet_length_bytes;
		if (!len || len > capacity || len > LR24_MAX_PACKET) return -EBADMSG;
		CHECK(lr20xx_radio_fifo_read_rx(&radio, data, len));
		if (rssi_dbm) {
			*rssi_dbm = flrc.rssi_avg_in_dbm;
		}
		return len;
	}
	CHECK(lr20xx_radio_common_get_rx_packet_length(&radio, &len));
	if (len > capacity || len > LR24_MAX_PACKET) return -EMSGSIZE;
	CHECK(lr20xx_radio_lora_get_packet_status(&radio, &status));
	if (!len || len != status.packet_length_bytes || status.crc != LR20XX_RADIO_LORA_CRC_ENABLED) {
		return -EBADMSG;
	}
	CHECK(lr20xx_radio_fifo_read_rx(&radio, data, len));
	if (rssi_dbm) {
		*rssi_dbm = status.rssi_pkt_in_dbm;
	}
	return len;
}

int lr24_recv(uint8_t *data, size_t capacity, int timeout_ms, int16_t *rssi_dbm)
{
	if (!opened) {
		return -ENODEV;
	}
	if (!data || !capacity || timeout_ms <= 0) {
		return -EINVAL;
	}
	int64_t deadline = k_uptime_get() + timeout_ms;
	int ret = armed ? 0 : packet_params(current_mode == LR24_DISCOVERY ? 255 : LR24_MAX_PACKET);
	if (ret) return ret;
	do {
		if (!armed) {
			ret = arm_rx();
			if (ret) return ret;
		}
		ret = wait_done(LR20XX_SYSTEM_IRQ_RX_DONE, deadline);
		if (!ret) {
			if (streaming) {
				CHECK(lr20xx_system_clear_irq_status(&radio, LR20XX_SYSTEM_IRQ_RX_DONE));
			}
			ret = read_packet(data, capacity, rssi_dbm);
			if (ret > 0 && streaming) return ret;
		}
		armed = false;
		ret = standby(ret);
		if (ret != -EBADMSG) return ret;
	} while (k_uptime_get() < deadline);
	return -ETIMEDOUT;
}
