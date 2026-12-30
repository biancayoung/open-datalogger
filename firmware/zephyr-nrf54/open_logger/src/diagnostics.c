/* SPDX-License-Identifier: Apache-2.0 */
#include "ol_control.h"
#include "ol_diagnostics.h"
#include "ol_services.h"

#include <errno.h>
#include <string.h>

#include <zephyr/audio/dmic.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/drivers/regulator.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(ol_diagnostics, LOG_LEVEL_INF);

#define CTRL_NODE DT_NODELABEL(open_datalogger)
#define CONTROL_GPIO(name) GPIO_DT_SPEC_GET(CTRL_NODE, name)
#define MIC_RATE 16000
#define MIC_BLOCK_BYTES (MIC_RATE / 10 * 2)
#define MIC_BLOCKS 8

K_MEM_SLAB_DEFINE_STATIC(mic_slab, MIC_BLOCK_BYTES, MIC_BLOCKS, 4);

static char boot_summary[196];

static int wait_busy(const struct gpio_dt_spec *busy, int wanted, int timeout_ms)
{
	int observed = -1;

	for (int i = 0; i < timeout_ms; ++i) {
		int ret = gpio_pin_get_dt(busy);

		if (ret < 0) {
			return ret;
		}
		if (ret != observed) {
			LOG_DBG("LoRa BUSY %d -> %d at %d ms", observed, ret, i);
			observed = ret;
		}
		if (ret == wanted) {
			return 0;
		}
		k_msleep(1);
	}
	return -ETIMEDOUT;
}

static int test_imu(char *text, size_t capacity)
{
	const struct device *bus = DEVICE_DT_GET(DT_NODELABEL(i2c30));
	const struct device *imu = DEVICE_DT_GET(DT_ALIAS(imu0));
	const struct device *supply = DEVICE_DT_GET(DT_NODELABEL(imu_vdd));
	struct sensor_value odr = {.val1 = 104, .val2 = 0};
	struct sensor_value a[3], g[3];
	uint8_t id = 0;
	bool driver_ready;
	int ret;

	driver_ready = device_is_ready(imu);
	if (!device_is_ready(bus) || !device_is_ready(supply)) {
		snprintk(text, capacity, "IMU bus/supply unavailable");
		return -ENODEV;
	}
	if (!regulator_is_enabled(supply)) {
		ret = regulator_enable(supply);
		if (ret) {
			snprintk(text, capacity, "IMU supply enable failed");
			return ret;
		}
		k_msleep(10);
	}
	ret = i2c_reg_read_byte(bus, 0x6a, 0x0f, &id);
	if (ret || id != 0x6a) {
		snprintk(text, capacity, "WHO_AM_I id=0x%02x (expected 0x6a), ret=%d", id, ret);
		return ret ? ret : -ENODEV;
	}
	if (!driver_ready) {
		snprintk(text, capacity, "WHO_AM_I=0x6a; Zephyr sensor initialization failed");
		return -ENODEV;
	}
	ret = sensor_attr_set(imu, SENSOR_CHAN_ACCEL_XYZ, SENSOR_ATTR_SAMPLING_FREQUENCY, &odr);
	if (!ret) {
		ret = sensor_attr_set(imu, SENSOR_CHAN_GYRO_XYZ,
				      SENSOR_ATTR_SAMPLING_FREQUENCY, &odr);
	}
	if (ret) {
		snprintk(text, capacity, "WHO_AM_I=0x6a; ODR 104 Hz setting failed: %d", ret);
		return ret;
	}
	for (int sample = 0; sample < 5; ++sample) {
		ret = sensor_sample_fetch(imu);
		if (!ret) {
			ret = sensor_channel_get(imu, SENSOR_CHAN_ACCEL_XYZ, a);
			LOG_DBG("IMU accel %d.%06d,%d.%06d,%d.%06d m/s2",
				a[0].val1, a[0].val2, a[1].val1, a[1].val2, a[2].val1, a[2].val2);
		}
		if (!ret) {
			ret = sensor_channel_get(imu, SENSOR_CHAN_GYRO_XYZ, g);
		}
		if (ret) {
			snprintk(text, capacity, "IMU sample %d fetch/get failed", sample);
			return ret;
		}
		k_msleep(100);
	}
	snprintk(text, capacity,
		 "WHO_AM_I=0x6a, ODR=104 Hz; accel m/s2=%d.%06d,%d.%06d,%d.%06d; "
		 "gyro rad/s=%d.%06d,%d.%06d,%d.%06d; calibration not tested",
		 a[0].val1, a[0].val2, a[1].val1, a[1].val2, a[2].val1, a[2].val2,
		 g[0].val1, g[0].val2, g[1].val1, g[1].val2, g[2].val1, g[2].val2);
	return 0;
}

static int test_mic(char *text, size_t capacity)
{
	const struct device *dmic = DEVICE_DT_GET(DT_ALIAS(dmic0));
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
	uint32_t peak = 0;
	int ret;

	if (!device_is_ready(dmic)) {
		snprintk(text, capacity, "PDM microphone unavailable");
		return -ENODEV;
	}
	ret = dmic_configure(dmic, &cfg);
	if (ret) {
		snprintk(text, capacity, "PDM configure failed");
		return ret;
	}
	ret = dmic_trigger(dmic, DMIC_TRIGGER_START);
	if (ret) {
		snprintk(text, capacity, "PDM start failed");
		return ret;
	}
	for (int block = 0; block < 10; ++block) {
		void *buffer = NULL;
		size_t size = 0;

		ret = dmic_read(dmic, 0, &buffer, &size, 2000);
		if (ret) {
			break;
		}
		if (size < 2 || (size & 1)) {
			k_mem_slab_free(&mic_slab, buffer);
			ret = -EIO;
			break;
		}
		const int16_t *samples = buffer;
		int64_t sum = 0;
		for (size_t i = 0; i < size / sizeof(*samples); ++i) {
			uint32_t value = samples[i] < 0 ?
				(uint32_t)(-(int32_t)samples[i]) : (uint32_t)samples[i];

			peak = MAX(peak, value);
			sum += samples[i];
		}
		LOG_DBG("MIC block=%d bytes=%u mean=%d", block, size, (int)(sum / (size / 2)));
		k_mem_slab_free(&mic_slab, buffer);
	}
	{
		int stop_ret = dmic_trigger(dmic, DMIC_TRIGGER_STOP);
		if (!ret) {
			ret = stop_ret;
		}
	}
	snprintk(text, capacity,
		 "16 kHz mono, 10 blocks (1 s), peak=%u; "
		 "PCM input check", peak);
	return ret;
}

static int test_lora(char *text, size_t capacity)
{
	const struct spi_dt_spec lora = SPI_DT_SPEC_GET(
		DT_NODELABEL(lora_probe), SPI_WORD_SET(8) | SPI_TRANSFER_MSB);
	const struct gpio_dt_spec power = CONTROL_GPIO(lora_power_gpios);
	const struct gpio_dt_spec reset = CONTROL_GPIO(lora_reset_gpios);
	const struct gpio_dt_spec busy = CONTROL_GPIO(lora_busy_gpios);
	const struct gpio_dt_spec power_5v = CONTROL_GPIO(power_5v_gpios);
	const struct gpio_dt_spec device_power = CONTROL_GPIO(device_power_gpios);
	uint8_t command[] = {0x01, 0x01};
	uint8_t dummy[4] = {0};
	uint8_t response[sizeof(dummy)] = {0};
	const struct spi_buf command_buf = {.buf = command, .len = sizeof(command)};
	const struct spi_buf dummy_buf = {.buf = dummy, .len = sizeof(dummy)};
	const struct spi_buf response_buf = {.buf = response, .len = sizeof(response)};
	const struct spi_buf_set command_set = {.buffers = &command_buf, .count = 1};
	const struct spi_buf_set dummy_set = {.buffers = &dummy_buf, .count = 1};
	const struct spi_buf_set response_set = {.buffers = &response_buf, .count = 1};
	bool lora_on = false;
	bool lora_was_on;
	int ret;

	if (!spi_is_ready_dt(&lora) || !gpio_is_ready_dt(&power) ||
	    !gpio_is_ready_dt(&reset) || !gpio_is_ready_dt(&busy) ||
	    !gpio_is_ready_dt(&power_5v) || !gpio_is_ready_dt(&device_power)) {
		snprintk(text, capacity, "LR2021 SPI/GPIO unavailable");
		return -ENODEV;
	}
	/* State flags, not pin reads: output pins cannot be read back on this
	 * GPIO driver, so the control state machine owns the truth.
	 */
	lora_was_on = ol_control_lora_powered();
	if (!ol_control_boost_enabled()) {
		snprintk(text, capacity, "Carrier 5 V rail is disabled");
		return -ENODEV;
	}
	ret = gpio_pin_configure_dt(&busy, GPIO_INPUT);
	if (!ret) {
		ret = gpio_pin_configure_dt(&reset, GPIO_OUTPUT_ACTIVE);
	}
	if (!ret) {
		ret = gpio_pin_configure_dt(&power, GPIO_OUTPUT_INACTIVE);
	}
	if (!ret) {
		ret = gpio_pin_set_dt(&power, 1);
		lora_on = ret == 0;
	}
	if (!ret) {
		k_msleep(50);
		ret = gpio_pin_set_dt(&reset, 0);
	}
	if (!ret) {
		k_msleep(1);
		ret = wait_busy(&busy, 0, 100);
	}
	if (!ret) {
		ret = spi_write_dt(&lora, &command_set);
	}
	if (!ret) {
		k_msleep(1);
		ret = wait_busy(&busy, 0, 100);
	}
	if (!ret) {
		ret = spi_transceive_dt(&lora, &dummy_set, &response_set);
	}
	if (!ret && (response[0] & 0x0e) != 0x06) {
		ret = -EPROTO;
	}
	if (lora_was_on) {
		/* Restore the host-selected LoRa enable state after the probe. */
		int power_ret = gpio_pin_set_dt(&power, 1);
		int reset_ret = gpio_pin_configure_dt(&reset, GPIO_OUTPUT_INACTIVE);
		int busy_ret = gpio_pin_configure_dt(&busy, GPIO_DISCONNECTED);

		if (!ret) {
			ret = power_ret ? power_ret : reset_ret ? reset_ret : busy_ret;
		}
	} else if (lora_on) {
		int power_ret = gpio_pin_set_dt(&power, 0);
		int reset_ret = gpio_pin_configure_dt(&reset, GPIO_INPUT);
		int busy_ret = gpio_pin_configure_dt(&busy, GPIO_DISCONNECTED);

		if (!ret) {
			ret = power_ret ? power_ret : reset_ret ? reset_ret : busy_ret;
		}
	} else {
		(void)gpio_pin_configure_dt(&reset, GPIO_INPUT);
		(void)gpio_pin_configure_dt(&busy, GPIO_DISCONNECTED);
	}
	snprintk(text, capacity,
		 "GET_VERSION only, no RF TX/RX; STAT1/STAT2/version: %02x %02x %02x %02x; "
		 "active-low reset; ret=%d",
		 response[0], response[1], response[2], response[3], ret);
	return ret;
}

void ol_diagnostics_run_boot(void)
{
	char detail[192];
	int imu = test_imu(detail, sizeof(detail));

	LOG_INF("Boot IMU: %s", detail);
	char imu_detail[88] = {0};

	if (imu) {
		snprintk(imu_detail, sizeof(imu_detail), "IMU: %.78s\n", detail);
	}
	int mic = test_mic(detail, sizeof(detail));

	LOG_INF("Boot microphone: %s", detail);
	int lora = test_lora(detail, sizeof(detail));

	LOG_INF("Boot LoRa: %s", detail);
	snprintk(boot_summary, sizeof(boot_summary), "Boot check: IMU=%s MIC=%s LoRa=%s SD=%s\n%s",
		 imu ? "failed" : "ok", mic ? "failed" : "capture-ok",
		 lora ? "failed" : "ok", ol_storage_mounted() ? "mounted" : "unavailable", imu_detail);
}

const char *ol_diagnostics_summary(void)
{
	return boot_summary;
}
