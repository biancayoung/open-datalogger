/* SPDX-License-Identifier: Apache-2.0 */
#include "ol_control.h"
#include "ol_integrated.h"
#include "ol_services.h"
#include "olp.h"

#include <errno.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ol_control, LOG_LEVEL_INF);

#define CONTROL_PAYLOAD_SIZE 12
#define CTRL_NODE DT_NODELABEL(open_datalogger)
#define CONTROL_GPIO(name) GPIO_DT_SPEC_GET(CTRL_NODE, name)
/* CN3165 status pins are open-drain with 100 kOhm pull-ups on the carrier.
 * Re-evaluate at most once per 250 ms. Five reads 20 ms apart must agree.
 */
#define CHARGE_READ_PERIOD_MS 250
#define CHARGE_DEBOUNCE_MS 20
#define CHARGE_SAMPLES 5
#define BATTERY_PRESENT_MIN_MV 2500
/* Battery voltage via the XIAO onboard nPM1300 gauge (module-internal gpio-i2c,
 * P1.17/P1.18, address 0x6b). The fetches take a few ms; 5 s is enough.
 */
#define BATTERY_READ_PERIOD_MS 5000

struct battery_soc_point {
	uint16_t millivolts;
	uint8_t percent;
};

/* Approximate open-circuit voltage curve for a single-cell 3.7 V Li-ion/LiPo.
 * The 1200 mAh cell capacity does not change this voltage-to-percent estimate.
 */
static const struct battery_soc_point battery_soc_curve[] = {
	{3000, 0}, {3300, 5}, {3500, 10}, {3600, 20}, {3700, 35},
	{3750, 45}, {3800, 55}, {3850, 65}, {3900, 75}, {4000, 85},
	{4100, 95}, {4200, 100},
};

/*
 * Netlist-verified (open_logger netlists + XIAO board dts): the carrier feeds
 * BAT+ through Q4/R65 into XIAO pad 40 (VBAT) with no divider, and the nRF54L20
 * SAD has no internal VBAT channel, so the nPM1300 gauge on the XIAO module is
 * the only software-visible battery-voltage route. The charger driver is
 * enabled by the board defconfig; this node is defined by the board dts.
 */
static const struct device *charger = DEVICE_DT_GET(DT_NODELABEL(pmic_charger));

static const struct gpio_dt_spec boost = CONTROL_GPIO(power_5v_gpios);
static const struct gpio_dt_spec dev3v3 = CONTROL_GPIO(device_power_gpios);
static const struct gpio_dt_spec grove_power = CONTROL_GPIO(grove_power_gpios);
static const struct gpio_dt_spec grove_enable = CONTROL_GPIO(grove_enable_gpios);
static const struct gpio_dt_spec uart_enable = CONTROL_GPIO(uart_grove_enable_gpios);
static const struct gpio_dt_spec lora_power = CONTROL_GPIO(lora_power_gpios);
static const struct gpio_dt_spec lora_reset = CONTROL_GPIO(lora_reset_gpios);
static const struct gpio_dt_spec charging = CONTROL_GPIO(charging_gpios);
static const struct gpio_dt_spec charge_done = CONTROL_GPIO(charge_done_gpios);
static K_MUTEX_DEFINE(control_mutex);
static K_MUTEX_DEFINE(grove_mutex);

static uint8_t power_mode = OL_POWER_ACTIVE;
static atomic_t boost_enabled;
static atomic_t device_3v3_enabled;
static bool restore_device_3v3;
static bool grove_converter_requested = true;
static bool uart_enabled;
static bool lora_powered;
static uint8_t grove_voltage;
static uint8_t grove_rail_select;
static uint8_t battery_percent = 0xff;
static uint16_t battery_mv;
static bool battery_voltage_valid;
static uint8_t charge_state = OL_CHARGE_UNKNOWN;
static uint8_t supported_controls;
static uint32_t charge_read_at_ms;
static uint32_t battery_read_at_ms;

static uint8_t battery_percent_from_voltage(uint16_t millivolts)
{
	if (millivolts <= battery_soc_curve[0].millivolts) {
		return battery_soc_curve[0].percent;
	}
	for (size_t i = 1; i < ARRAY_SIZE(battery_soc_curve); i++) {
		const struct battery_soc_point *lower = &battery_soc_curve[i - 1];
		const struct battery_soc_point *upper = &battery_soc_curve[i];

		if (millivolts <= upper->millivolts) {
			uint32_t voltage_span = upper->millivolts - lower->millivolts;
			uint32_t voltage_offset = millivolts - lower->millivolts;
			uint32_t percent_span = upper->percent - lower->percent;

			return lower->percent + (percent_span * voltage_offset) / voltage_span;
		}
	}
	return 100;
}

/*
 * Carrier power sequence for the equipment boot path, run at POST_KERNEL 60:
 * after GPIO (40) but before CONFIG_SENSOR_INIT_PRIORITY (90), so the SHT4x
 * driver init (which performs a soft reset on the bus) finds the Grove rail
 * live. Preselect the configured rail with D21 before enabling U11.
 */
static int open_logger_power_up(void)
{
	const struct device *ports[] = {
		boost.port, dev3v3.port, grove_power.port, grove_enable.port,
	};
	int ret;

	for (size_t i = 0; i < ARRAY_SIZE(ports); i++) {
		if (!device_is_ready(ports[i])) {
			LOG_ERR("Carrier power GPIO controller not ready");
			return -ENODEV;
		}
	}
	const bool camera = IS_ENABLED(CONFIG_OPEN_LOGGER_VISION_BOOT);

	ret = gpio_pin_configure_dt(&grove_power, camera ? GPIO_OUTPUT_INACTIVE : GPIO_OUTPUT_ACTIVE);
	if (!ret) {
		ret = gpio_pin_configure_dt(&grove_enable, GPIO_OUTPUT_INACTIVE);
	}
	if (!ret) {
		ret = gpio_pin_configure_dt(&boost, GPIO_OUTPUT_INACTIVE);
	}
	if (!ret) {
		ret = gpio_pin_configure_dt(&dev3v3, GPIO_OUTPUT_INACTIVE);
	}
	if (!ret) {
		ret = gpio_pin_set_dt(&boost, 1);
		if (!ret) {
			atomic_set(&boost_enabled, 1);
		}
	}
	if (!ret) {
		k_msleep(10);
		ret = gpio_pin_set_dt(&dev3v3, 1);
		if (!ret) {
			atomic_set(&device_3v3_enabled, 1);
		}
	}
	if (!ret) {
		k_msleep(100);
		grove_rail_select = camera ? OL_GROVE_VOLTAGE_5V : OL_GROVE_VOLTAGE_3V3;
		ret = gpio_pin_set_dt(&grove_enable, 1);
	}
	if (ret) {
		LOG_ERR("Carrier power sequence failed: %d", ret);
		return ret;
	}
	grove_voltage = grove_rail_select;
	LOG_INF("Grove PR1=%d", !camera);
	return 0;
}

SYS_INIT(open_logger_power_up, POST_KERNEL, 60);

/*
 * PR1 selects the shared Grove supply. Grove_OE gates all U11 channels.
 * J4 also shares SCL0/SDA0 directly with the MCU, so turning off U11
 * leaves the J4 direct path connected.
 * SD is routed through storage.c so the FAT filesystem is unmounted first.
 * Enabled state is tracked in variables: output pins cannot be read back on
 * this GPIO driver (input buffers are disconnected on output configure).
 */
static uint8_t read_peripherals(void)
{
	uint8_t mask = 0;

	if (ol_storage_power_enabled()) {
		mask |= OL_PERIPHERAL_SD;
	}
	if (grove_voltage != OL_GROVE_VOLTAGE_OFF) {
		mask |= OL_PERIPHERAL_GROVE_I2C;
	}
	if (uart_enabled) {
		mask |= OL_PERIPHERAL_GROVE_UART;
	}
	if (lora_powered) {
		mask |= OL_PERIPHERAL_LORA;
	}
	if (atomic_get(&device_3v3_enabled)) {
		mask |= OL_PERIPHERAL_DEVICE_3V3;
	}
	if (ol_control_boost_enabled()) {
		mask |= OL_PERIPHERAL_BOOST_5V;
	}
	return mask;
}

/* CN3165 status pins, open-drain and active-low, with carrier pull-ups.
 * Read the physical levels without applying the GPIO_ACTIVE_LOW inversion:
 *   CHRG low / DONE high : charging
 *   CHRG high / DONE low : charge complete or battery absent (CN3165 makes
 *                          these electrically indistinguishable)
 *   both high            : not charging
 *   both low             : CHRG wins, report charging
 * A valid nPM1300 reading below 2.5 V reports battery disconnected. Unstable
 * reads keep prior state. CHRG is checked first if both open-drain outputs are
 * asserted, avoiding a false "full" indication while charging.
 */
static void read_charge_state_locked(void)
{
	bool pin_ok = true;
	bool chrg_low;
	bool done_low;
	int chrg;
	int done;

	if (battery_voltage_valid && battery_mv < BATTERY_PRESENT_MIN_MV) {
		charge_state = OL_CHARGE_BATTERY_DISCONNECTED;
		return;
	}
	if (!gpio_is_ready_dt(&charging) || !gpio_is_ready_dt(&charge_done)) {
		charge_state = OL_CHARGE_UNKNOWN;
		return;
	}
	chrg = gpio_pin_get_raw(charging.port, charging.pin);
	done = gpio_pin_get_raw(charge_done.port, charge_done.pin);
	if (chrg < 0 || done < 0) {
		return;
	}
	chrg_low = chrg == 0;
	done_low = done == 0;
	for (int i = 1; i < CHARGE_SAMPLES; i++) {
		k_msleep(CHARGE_DEBOUNCE_MS);
		chrg = gpio_pin_get_raw(charging.port, charging.pin);
		done = gpio_pin_get_raw(charge_done.port, charge_done.pin);
		if (chrg < 0 || done < 0 || (chrg == 0) != chrg_low ||
		    (done == 0) != done_low) {
			pin_ok = false; /* Bouncing or read error: keep previous state. */
			break;
		}
	}
	if (!pin_ok) {
		return;
	}
	if (chrg_low) {
		charge_state = OL_CHARGE_CHARGING;
	} else if (done_low) {
		charge_state = OL_CHARGE_FULL_OR_BATTERY_DISCONNECTED;
	} else {
		charge_state = OL_CHARGE_NOT_CHARGING;
	}
}

/*
 * nPM1300 gauge voltage, in millivolts (driver converts raw * 5000 / 1024).
 * On any failure the previous reading stands. battery_voltage_valid separates
 * a successful zero/low reading from a gauge that has not returned data yet.
 */
static void read_battery_mv_locked(void)
{
	struct sensor_value voltage;

	if (!device_is_ready(charger)) {
		return;
	}
	if (!sensor_sample_fetch(charger) &&
	    !sensor_channel_get(charger, SENSOR_CHAN_GAUGE_VOLTAGE, &voltage)) {
		int64_t millivolts = sensor_value_to_milli(&voltage);

		if (millivolts < 0) {
			millivolts = 0;
		} else if (millivolts > UINT16_MAX) {
			millivolts = UINT16_MAX;
		}
		battery_mv = (uint16_t)millivolts;
		battery_voltage_valid = true;
		battery_percent = battery_mv < BATTERY_PRESENT_MIN_MV ? 0xff :
			battery_percent_from_voltage(battery_mv);
	}
}

static int control_snapshot_unlocked(uint8_t *out, size_t capacity)
{
	uint32_t now = k_uptime_get_32();

	/* Keep the displayed battery voltage fresh independently of charge state. */
	if (now - battery_read_at_ms >= BATTERY_READ_PERIOD_MS) {
		battery_read_at_ms = now;
		read_battery_mv_locked();
	}
	if (now - charge_read_at_ms >= CHARGE_READ_PERIOD_MS) {
		charge_read_at_ms = now;
		read_charge_state_locked();
	}
	if (capacity < CONTROL_PAYLOAD_SIZE) {
		return -ENOSPC;
	}
	memset(out, 0, CONTROL_PAYLOAD_SIZE);
	out[0] = OLP_VERSION;
	out[1] = power_mode;
	out[2] = grove_voltage;
	out[3] = battery_percent;
	out[4] = battery_mv;
	out[5] = battery_mv >> 8;
	out[6] = charge_state;
	out[7] = read_peripherals();
	out[8] = supported_controls;
	/* Raw CN3165 pin levels, kept in the reserved cells for hardware
	 * bring-up diagnostics: 1 = electrically high (released).
	 */
	out[9] = gpio_pin_get_raw(charging.port, charging.pin) > 0 ? 1 : 0;
	out[10] = gpio_pin_get_raw(charge_done.port, charge_done.pin) > 0 ? 1 : 0;
	out[11] = (grove_rail_select == OL_GROVE_VOLTAGE_5V ?
		   ol_control_boost_enabled() : ol_control_carrier_power_ready()) ?
		  grove_rail_select : OL_GROVE_VOLTAGE_OFF;
	return CONTROL_PAYLOAD_SIZE;
}

void ol_control_init(void)
{
	int ret = 0;

	if (!gpio_is_ready_dt(&grove_power) || !gpio_is_ready_dt(&grove_enable) ||
	    !gpio_is_ready_dt(&uart_enable) || !gpio_is_ready_dt(&lora_power) ||
	    !gpio_is_ready_dt(&lora_reset) || !gpio_is_ready_dt(&charging) ||
	    !gpio_is_ready_dt(&charge_done)) {
		LOG_ERR("Peripheral control GPIO unavailable");
		return;
	}
	ret = gpio_pin_configure_dt(&uart_enable, GPIO_OUTPUT_INACTIVE);
	if (!ret) {
		ret = gpio_pin_configure_dt(&lora_power, GPIO_OUTPUT_INACTIVE);
	}
	if (!ret) {
		ret = gpio_pin_configure_dt(&lora_reset, GPIO_OUTPUT_INACTIVE);
	}
	if (!ret) {
		ret = gpio_pin_configure_dt(&charging, GPIO_INPUT);
	}
	if (!ret) {
		ret = gpio_pin_configure_dt(&charge_done, GPIO_INPUT);
	}
	if (ret) {
		LOG_ERR("Peripheral control init failed: %d", ret);
		return;
	}
	supported_controls = OL_SUPPORT_POWER_MODE | OL_SUPPORT_PERIPHERALS |
			     OL_SUPPORT_ULTRA_LOW;
	if (grove_rail_select) {
		supported_controls |= OL_SUPPORT_GROVE_VOLTAGE | OL_SUPPORT_CARRIER_RAILS;
		if (IS_ENABLED(CONFIG_OPEN_LOGGER_GROVE_5V)) {
			supported_controls |= OL_SUPPORT_GROVE_5V;
		}
	}
	/* Battery bit is only advertised when the nPM1300 gauge is readable;
	 * the percentage stays unknown until a battery discharge curve exists.
	 */
	if (device_is_ready(charger)) {
		supported_controls |= OL_SUPPORT_BATTERY;
	}
	/* Read the NPM1300 voltage and CN3165 status at startup. */
	read_battery_mv_locked();
	read_charge_state_locked();
}

uint8_t ol_control_power_mode(void)
{
	return power_mode;
}

bool ol_control_carrier_power_ready(void)
{
	return ol_control_boost_enabled() && atomic_get(&device_3v3_enabled);
}

bool ol_control_boost_enabled(void)
{
	return atomic_get(&boost_enabled) != 0;
}

bool ol_control_lora_powered(void)
{
	return lora_powered;
}

bool ol_control_grove_acquire(uint8_t voltage)
{
	if (k_mutex_lock(&grove_mutex, K_MSEC(10))) {
		return false;
	}
	if (grove_voltage != voltage || voltage == OL_GROVE_VOLTAGE_OFF) {
		k_mutex_unlock(&grove_mutex);
		return false;
	}
	return true;
}

void ol_control_grove_release(void)
{
	k_mutex_unlock(&grove_mutex);
}

void ol_control_battery_snapshot(uint16_t *mv, uint8_t *percent, uint8_t *charge)
{
	k_mutex_lock(&control_mutex, K_FOREVER);
	if (k_uptime_get_32() - battery_read_at_ms >= BATTERY_READ_PERIOD_MS) {
		battery_read_at_ms = k_uptime_get_32();
		read_battery_mv_locked();
	}
	if (k_uptime_get_32() - charge_read_at_ms >= CHARGE_READ_PERIOD_MS) {
		charge_read_at_ms = k_uptime_get_32();
		read_charge_state_locked();
	}
	*mv = battery_mv;
	*percent = battery_percent;
	*charge = charge_state;
	k_mutex_unlock(&control_mutex);
}

static int set_grove_converter_locked(bool enabled)
{
	uint8_t mode = enabled ? grove_rail_select : OL_GROVE_VOLTAGE_OFF;
	int ret;

	if (grove_voltage == mode) {
		return 0;
	}
	ret = gpio_pin_set_dt(&grove_enable, enabled);
	if (!ret) {
		grove_voltage = mode;
	}
	return ret;
}

static int set_grove_voltage_locked(uint8_t voltage)
{
	int ret;

	if (!(supported_controls & OL_SUPPORT_GROVE_VOLTAGE) ||
	    (voltage == OL_GROVE_VOLTAGE_5V &&
	     !(supported_controls & OL_SUPPORT_GROVE_5V))) {
		return -ENOTSUP;
	}
	if ((voltage == OL_GROVE_VOLTAGE_3V3 && !ol_control_carrier_power_ready()) ||
	    (voltage == OL_GROVE_VOLTAGE_5V && !ol_control_boost_enabled())) {
		return -EACCES;
	}

	k_mutex_lock(&grove_mutex, K_FOREVER);
	ret = set_grove_converter_locked(false);
	if (!ret && voltage && voltage != grove_rail_select) {
		ret = gpio_pin_set_dt(&grove_power, voltage == OL_GROVE_VOLTAGE_3V3);
		if (!ret) {
			grove_rail_select = voltage;
			k_msleep(10);
		}
	}
	if (!ret) {
		grove_converter_requested = voltage != OL_GROVE_VOLTAGE_OFF;
		ret = set_grove_converter_locked(grove_converter_requested);
	}
	k_mutex_unlock(&grove_mutex);
	return ret;
}

static int set_power_mode_locked(uint8_t mode)
{
	if (mode > OL_POWER_ULTRA_LOW) {
		return -EINVAL;
	}
	/* Low/ultra pause continuous IMU/MIC capture; BLE stays available. */
	ol_telemetry_pause_reason(OL_TELEMETRY_PAUSE_POWER, mode != OL_POWER_ACTIVE);
	power_mode = mode;
	return 0;
}

static int set_lora_power(uint8_t requested)
{
	bool enable = requested & OL_PERIPHERAL_LORA;
	int ret;

	if (!enable) {
		ret = gpio_pin_set_dt(&lora_power, 0);
		if (!ret) {
			lora_powered = false;
		}
		(void)gpio_pin_configure_dt(&lora_reset, GPIO_INPUT);
		return ret;
	}
	if (lora_powered) {
		return 0;
	}
	/* Active-low reset: assert while the rail rises, then release. */
	ret = gpio_pin_configure_dt(&lora_reset, GPIO_OUTPUT_ACTIVE);
	if (!ret) {
		ret = gpio_pin_configure_dt(&lora_power, GPIO_OUTPUT_INACTIVE);
	}
	if (!ret) {
		ret = gpio_pin_set_dt(&lora_power, 1);
	}
	if (!ret) {
		k_msleep(50);
		ret = gpio_pin_set_dt(&lora_reset, 0);
	}
	if (ret) {
		(void)gpio_pin_set_dt(&lora_power, 0);
	} else {
		lora_powered = true;
	}
	return ret;
}

/* The mirror session owns LR2021 from reset to standby. Its previous
 * manual power state is restored on every exit, including cancellation. */
int ol_control_radio_claim(bool *was_on)
{
	k_mutex_lock(&control_mutex, K_FOREVER);
	*was_on = lora_powered;
	int ret = -EACCES;

	if (power_mode == OL_POWER_ACTIVE && ol_control_carrier_power_ready() &&
	    ol_storage_mounted()) {
		ret = set_lora_power(OL_PERIPHERAL_LORA);
		if (!ret && *was_on) {
			ret = gpio_pin_set_dt(&lora_reset, 1);
			k_msleep(5);
			if (!ret) {
				ret = gpio_pin_set_dt(&lora_reset, 0);
			}
		}
	}
	k_mutex_unlock(&control_mutex);
	return ret;
}

int ol_control_radio_release(bool was_on)
{
	k_mutex_lock(&control_mutex, K_FOREVER);
	int ret = set_lora_power(was_on ? OL_PERIPHERAL_LORA : 0);

	k_mutex_unlock(&control_mutex);
	return ret;
}

static int set_uart_enable(bool enabled)
{
	int ret = gpio_pin_set_dt(&uart_enable, enabled);

	if (!ret) {
		uart_enabled = enabled;
	}
	return ret;
}

static int set_device_3v3_locked(bool enabled)
{
	int ret = 0;

	if (enabled && !ol_control_boost_enabled()) {
		return -EACCES;
	}
	if (!!atomic_get(&device_3v3_enabled) == enabled) {
		return 0;
	}
	if (!enabled) {
		ret = ol_storage_set_power(false);
		if (!ret) {
			ret = set_uart_enable(false);
		}
		if (ret) {
			return ret;
		}
	}

	k_mutex_lock(&grove_mutex, K_FOREVER);
	if (!enabled && grove_rail_select == OL_GROVE_VOLTAGE_3V3) {
		ret = set_grove_converter_locked(false);
	}
	if (!ret) {
		ret = gpio_pin_set_dt(&dev3v3, enabled);
		if (!ret) {
			atomic_set(&device_3v3_enabled, enabled);
		}
	}
	if (!ret && enabled) {
		k_msleep(30);
		if (grove_rail_select == OL_GROVE_VOLTAGE_3V3) {
			ret = set_grove_converter_locked(grove_converter_requested);
		}
	}
	k_mutex_unlock(&grove_mutex);
	return ret;
}

static int set_boost_locked(bool enabled)
{
	int ret;

	if (enabled) {
		if (!ol_control_boost_enabled()) {
			ret = gpio_pin_set_dt(&boost, 1);
			if (ret) {
				return ret;
			}
			k_msleep(10);
			atomic_set(&boost_enabled, 1);
		}
		if (restore_device_3v3) {
			ret = set_device_3v3_locked(true);
			if (ret) {
				return ret;
			}
			restore_device_3v3 = false;
		}
		return 0;
	}
	if (!ol_control_boost_enabled()) {
		return 0;
	}

	restore_device_3v3 |= ol_control_carrier_power_ready();
	ret = set_device_3v3_locked(false);
	if (!ret) {
		ret = set_lora_power(0);
	}
	if (ret) {
		return ret;
	}

	k_mutex_lock(&grove_mutex, K_FOREVER);
	ret = set_grove_converter_locked(false);
	if (!ret) {
		ret = gpio_pin_set_dt(&boost, 0);
		if (!ret) {
			atomic_set(&boost_enabled, 0);
			/* Restart with VIN1 selected. 5 V requires a fresh selection. */
			ret = gpio_pin_set_dt(&grove_power, 1);
			if (!ret) {
				grove_rail_select = OL_GROVE_VOLTAGE_3V3;
			}
		}
	}
	k_mutex_unlock(&grove_mutex);
	return ret;
}

static int set_peripherals(uint8_t requested, uint8_t change_mask, uint8_t *out, size_t capacity)
{
	const uint8_t switches = OL_PERIPHERAL_SD | OL_PERIPHERAL_GROVE_UART |
				 OL_PERIPHERAL_LORA;
	const uint8_t legacy_mask = switches | OL_PERIPHERAL_GROVE_I2C;
	bool sd;
	bool sd_current;
	int ret = 0;

	if (!(supported_controls & OL_SUPPORT_PERIPHERALS)) {
		return -ENOTSUP;
	}
	if ((requested & ~legacy_mask) ||
	    (change_mask && ((change_mask & ~switches) || (requested & ~change_mask)))) {
		return -EINVAL;
	}
	if (k_mutex_lock(&control_mutex, K_MSEC(1000))) {
		return -EBUSY;
	}
	if (ol_sync_active()) {
		k_mutex_unlock(&control_mutex);
		return -EBUSY;
	}
	if (change_mask) {
		requested |= read_peripherals() & legacy_mask & ~change_mask;
	}
	/* I2C is enabled by the voltage selector, not by a standalone bit write. */
	if (!!(requested & OL_PERIPHERAL_GROVE_I2C) !=
	    (grove_voltage != OL_GROVE_VOLTAGE_OFF)) {
		ret = -EINVAL;
		goto out;
	}
	if (((requested & (OL_PERIPHERAL_SD | OL_PERIPHERAL_GROVE_UART)) &&
	     !ol_control_carrier_power_ready()) ||
	    ((requested & OL_PERIPHERAL_LORA) && !ol_control_boost_enabled())) {
		ret = -EACCES;
		goto out;
	}
	sd = requested & OL_PERIPHERAL_SD;
	sd_current = ol_storage_power_enabled();
	if (sd && !sd_current && power_mode == OL_POWER_ULTRA_LOW) {
		ret = -EBUSY;
		goto out;
	}
	if (sd != sd_current) {
		ret = ol_storage_set_power(sd);
		if (ret) {
			goto out;
		}
	}
	ret = set_uart_enable((requested & OL_PERIPHERAL_GROVE_UART) != 0);
	if (!ret) {
		ret = set_lora_power(requested);
	}
	if (!ret) {
		ret = control_snapshot_unlocked(out, capacity);
	}
out:
	k_mutex_unlock(&control_mutex);
	return ret;
}

int ol_control_snapshot(uint8_t *out, size_t capacity)
{
	int ret;

	k_mutex_lock(&control_mutex, K_FOREVER);
	ret = control_snapshot_unlocked(out, capacity);
	k_mutex_unlock(&control_mutex);
	return ret;
}

int ol_control_set(const uint8_t *request, size_t length, uint8_t *out,
		   size_t capacity)
{
	uint16_t value;
	int ret;

	if (length != 3) {
		return -EINVAL;
	}
	value = (uint16_t)request[1] | ((uint16_t)request[2] << 8);
	if (ol_sync_active() &&
	    (request[0] == OL_CONTROL_BOOST_5V || request[0] == OL_CONTROL_DEVICE_3V3 ||
	     request[0] == OL_CONTROL_PERIPHERALS || request[0] == OL_CONTROL_POWER_MODE)) {
		return -EBUSY;
	}
	switch (request[0]) {
	case OL_CONTROL_PERIPHERALS:
		return set_peripherals((uint8_t)value, value >> 8, out, capacity);
	case OL_CONTROL_POWER_MODE:
		if (value > OL_POWER_ULTRA_LOW) {
			return -EINVAL;
		}
		if (k_mutex_lock(&control_mutex, K_MSEC(1000))) {
			return -EBUSY;
		}
		ret = ol_sync_active() ? -EBUSY : set_power_mode_locked((uint8_t)value);
		if (!ret) {
			ret = control_snapshot_unlocked(out, capacity);
		}
		k_mutex_unlock(&control_mutex);
		return ret;
	case OL_CONTROL_DEVICE_3V3:
	case OL_CONTROL_BOOST_5V:
		if (value > 1) {
			return -EINVAL;
		}
		if (!(supported_controls & OL_SUPPORT_CARRIER_RAILS)) {
			return -ENOTSUP;
		}
		if (k_mutex_lock(&control_mutex, K_MSEC(1000))) {
			return -EBUSY;
		}
		ret = ol_sync_active() ? -EBUSY : request[0] == OL_CONTROL_DEVICE_3V3 ?
		      set_device_3v3_locked(value) : set_boost_locked(value);
		if (!ret) {
			ret = control_snapshot_unlocked(out, capacity);
		}
		k_mutex_unlock(&control_mutex);
		return ret;
	case OL_CONTROL_GROVE_VOLTAGE:
		if (value > OL_GROVE_VOLTAGE_5V) {
			return -EINVAL;
		}
		if (k_mutex_lock(&control_mutex, K_MSEC(1000))) {
			return -EBUSY;
		}
		ret = set_grove_voltage_locked((uint8_t)value);
		if (!ret) {
			ret = control_snapshot_unlocked(out, capacity);
		}
		k_mutex_unlock(&control_mutex);
		return ret;
	default:
		return -ENOTSUP;
	}
}
