/* SPDX-License-Identifier: Apache-2.0 */

#include "epd_154d.h"

#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/kernel.h>

#include "epd_154d_core.h"

#define EPD_NODE DT_ALIAS(epd0)
#define EPD_BUSY_POLL_MS 5

/* Zephyr 4.3 warns for the required explicit zero-delay form. */
#ifdef SPI_DEPRECATE_DELAY_WARN
#undef SPI_DEPRECATE_DELAY_WARN
#define SPI_DEPRECATE_DELAY_WARN
#endif

static const struct spi_dt_spec epd_spi =
	SPI_DT_SPEC_GET(EPD_NODE, SPI_WORD_SET(8) | SPI_TRANSFER_MSB, 0);
static const struct gpio_dt_spec epd_dc = GPIO_DT_SPEC_GET(EPD_NODE, dc_gpios);
static const struct gpio_dt_spec epd_reset =
	GPIO_DT_SPEC_GET(EPD_NODE, reset_gpios);
static const struct gpio_dt_spec epd_busy = GPIO_DT_SPEC_GET(EPD_NODE, busy_gpios);

static struct epd_154d_core epd_core;
static bool epd_core_available;
static bool epd_initialized;

static int bus_reset(bool asserted, void *context)
{
	(void)context;
	return gpio_pin_set_dt(&epd_reset, asserted);
}

static int bus_write_command(uint8_t command, void *context)
{
	struct spi_buf buffer = {
		.buf = &command,
		.len = 1,
	};
	const struct spi_buf_set buffers = {
		.buffers = &buffer,
		.count = 1,
	};
	int result;

	(void)context;
	result = gpio_pin_set_dt(&epd_dc, 0);
	if (result < 0) {
		return result;
	}

	return spi_write_dt(&epd_spi, &buffers);
}

static int bus_write_data(const uint8_t *data, size_t length, void *context)
{
	struct spi_buf buffer = {
		.buf = (void *)data,
		.len = length,
	};
	const struct spi_buf_set buffers = {
		.buffers = &buffer,
		.count = 1,
	};
	int result;

	(void)context;
	result = gpio_pin_set_dt(&epd_dc, 1);
	if (result < 0) {
		return result;
	}

	return spi_write_dt(&epd_spi, &buffers);
}

static int bus_wait_ready(int32_t timeout_ms, void *context)
{
	int32_t elapsed_ms = 0;

	(void)context;
	for (;;) {
		/* Use raw level semantics, matching the pre-regression driver:
		 * GDEM0154F51H BUSY is active-low (raw 0 == busy, raw 1 == idle).
		 * Reading the raw pin avoids any dependency on the dts polarity
		 * flag and cannot mis-classify an idle panel as busy.
		 */
		const int busy = gpio_pin_get_raw(epd_busy.port, epd_busy.pin);

		if (busy < 0) {
			return busy;
		}
		if (busy != 0) {
			return 0;
		}
		if (elapsed_ms >= timeout_ms) {
			return -ETIMEDOUT;
		}

		k_msleep(EPD_BUSY_POLL_MS);
		elapsed_ms += EPD_BUSY_POLL_MS;
	}
}

static void bus_delay_ms(int32_t delay_ms, void *context)
{
	(void)context;
	k_msleep(delay_ms);
}

static const struct epd_154d_bus epd_bus = {
	.reset = bus_reset,
	.write_command = bus_write_command,
	.write_data = bus_write_data,
	.wait_ready = bus_wait_ready,
	.delay_ms = bus_delay_ms,
	.context = NULL,
};

int epd_154d_init(void)
{
	int result;

	if (epd_initialized) {
		return 0;
	}
	if (!spi_is_ready_dt(&epd_spi) || !device_is_ready(epd_dc.port) ||
	    !device_is_ready(epd_reset.port) || !device_is_ready(epd_busy.port)) {
		return -ENODEV;
	}

	result = gpio_pin_configure_dt(&epd_dc, GPIO_OUTPUT_INACTIVE);
	if (result < 0) {
		return result;
	}
	result = gpio_pin_configure_dt(&epd_reset, GPIO_OUTPUT_INACTIVE);
	if (result < 0) {
		return result;
	}
	result = gpio_pin_configure_dt(&epd_busy, GPIO_INPUT);
	if (result < 0) {
		return result;
	}

	epd_core_available = true;
	result = epd_154d_core_init(&epd_core, &epd_bus);
	if (result < 0) {
		return result;
	}

	epd_initialized = true;
	return 0;
}

int epd_154d_begin_image(void)
{
	if (!epd_initialized) {
		return -ENODEV;
	}

	return epd_154d_core_begin_image(&epd_core);
}

int epd_154d_write_image(const uint8_t *data, size_t length)
{
	if (!epd_initialized) {
		return -ENODEV;
	}

	return epd_154d_core_write_image(&epd_core, data, length);
}

int epd_154d_refresh(void)
{
	if (!epd_initialized) {
		return -ENODEV;
	}

	return epd_154d_core_refresh(&epd_core);
}

int epd_154d_abort(void)
{
	if (!epd_core_available) {
		return -ENODEV;
	}

	epd_initialized = false;
	epd_core_available = false;
	return epd_154d_core_sleep(&epd_core);
}
