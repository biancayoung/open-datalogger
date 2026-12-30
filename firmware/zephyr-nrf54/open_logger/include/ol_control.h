/* SPDX-License-Identifier: Apache-2.0 */
#ifndef OPEN_LOGGER_CONTROL_H
#define OPEN_LOGGER_CONTROL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum ol_control_item {
	OL_CONTROL_POWER_MODE = 1,
	OL_CONTROL_GROVE_VOLTAGE = 2,
	OL_CONTROL_PERIPHERALS = 3,
	OL_CONTROL_DEVICE_3V3 = 4,
	OL_CONTROL_BOOST_5V = 5,
};

enum ol_power_mode {
	OL_POWER_ACTIVE = 0,
	OL_POWER_LOW = 1,
	OL_POWER_ULTRA_LOW = 2,
};

enum ol_grove_voltage {
	OL_GROVE_VOLTAGE_OFF = 0,
	OL_GROVE_VOLTAGE_3V3 = 1,
	OL_GROVE_VOLTAGE_5V = 2,
};

enum ol_peripheral {
	OL_PERIPHERAL_SD = (1u << 0),
	OL_PERIPHERAL_GROVE_I2C = (1u << 1),
	OL_PERIPHERAL_GROVE_UART = (1u << 2),
	OL_PERIPHERAL_LORA = (1u << 3),
	OL_PERIPHERAL_DEVICE_3V3 = (1u << 4),
	OL_PERIPHERAL_BOOST_5V = (1u << 5),
};

enum ol_control_support {
	OL_SUPPORT_POWER_MODE = (1u << 0),
	OL_SUPPORT_GROVE_VOLTAGE = (1u << 1),
	OL_SUPPORT_PERIPHERALS = (1u << 2),
	OL_SUPPORT_ULTRA_LOW = (1u << 3),
	OL_SUPPORT_BATTERY = (1u << 4),
	OL_SUPPORT_GROVE_5V = (1u << 5),
	OL_SUPPORT_CARRIER_RAILS = (1u << 6),
};

enum ol_charge_state {
	OL_CHARGE_UNKNOWN = 0,
	OL_CHARGE_NOT_CHARGING = 1,
	OL_CHARGE_CHARGING = 2,
	OL_CHARGE_FULL = 3,
	OL_CHARGE_FAULT = 4,
	OL_CHARGE_BATTERY_DISCONNECTED = 5,
	OL_CHARGE_FULL_OR_BATTERY_DISCONNECTED = 6,
};

int ol_control_snapshot(uint8_t *out, size_t capacity);
int ol_control_set(const uint8_t *request, size_t length, uint8_t *out,
		   size_t capacity);
void ol_control_init(void);
uint8_t ol_control_power_mode(void);
/* True when both upstream carrier rails are enabled. */
bool ol_control_carrier_power_ready(void);
bool ol_control_boost_enabled(void);
bool ol_control_lora_powered(void);
int ol_control_radio_claim(bool *was_on);
int ol_control_radio_release(bool was_on);
/* Keep the supply and converter stable across a J5 transaction. */
bool ol_control_grove_acquire(uint8_t voltage);
void ol_control_grove_release(void);
/* Battery facts for the unified CSV record: voltage comes from the XIAO
 * onboard nPM1300 gauge (refreshed at most every 5 s), charge state from the
 * carrier CN3165 status pins. Voltage stays 0 while the gauge is unreadable.
 */
void ol_control_battery_snapshot(uint16_t *mv, uint8_t *percent, uint8_t *charge);

#endif
