/* SPDX-License-Identifier: Apache-2.0 */
#ifndef OPEN_LOGGER_IMU_UNITS_H
#define OPEN_LOGGER_IMU_UNITS_H

/*
 * SI -> telemetry unit conversion (see docs/protocol.md):
 *   accel_mg  = m/s^2 * 1000 / g          (1 g = 9.80665 m/s^2)
 *   gyro_mdps = rad/s  * 180/pi * 1000
 * These are pure functions shared by telemetry.c and tests/imu_units so the
 * firmware and the unit tests cannot drift apart.
 */
#include <stdint.h>

#include <zephyr/drivers/sensor.h>

static inline int32_t ol_imu_si_to_mg(const struct sensor_value *accel)
{
	int64_t micro = (int64_t)accel->val1 * 1000000 + accel->val2;

	return (int32_t)((micro * 1000) / 9806650);
}

static inline int32_t ol_imu_si_to_mdps(const struct sensor_value *gyro)
{
	int64_t micro = (int64_t)gyro->val1 * 1000000 + gyro->val2;

	return (int32_t)((micro * 57295780) / 1000000000);
}

#endif