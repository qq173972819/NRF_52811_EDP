/* SPDX-License-Identifier: Apache-2.0 */

#include "epd_154d.h"

#include "app_config.h"

#include <errno.h>
#include <stdbool.h>
#if APP_FEATURE_SELF_TEST_PATTERN
#include <string.h>
#endif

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

#if APP_FEATURE_SELF_TEST_PATTERN

/* ---- 上电自检图：白底 + 上排黑白红黄方块 + 下方 XiaoWuAI-V2 黑字 ----
 * 整帧 105984B 远超 nRF52 RAM，故逐行生成 192B 经正常写行路径流式写入。
 * 颜色编码遵循 2bpp 协议：00 黑 / 01 白 / 10 黄 / 11 红。
 */
enum test_color {
	TEST_BLACK = 0x00U,
	TEST_WHITE = 0x01U,
	TEST_YELLOW = 0x02U,
	TEST_RED = 0x03U,
};

#define TEST_SQUARE_SIZE 64U
#define TEST_SQUARE_GAP 24U
#define TEST_SQUARE_X0 176U
#define TEST_SQUARE_Y0 150U
#define TEST_SQUARE_COUNT 4U

#define TEST_FONT_W 5U
#define TEST_FONT_H 7U
#define TEST_FONT_ADV 6U
#define TEST_FONT_SCALE 4U
#define TEST_TEXT_LEN 11U
#define TEST_TEXT_X ((EPD_154D_WIDTH - (TEST_TEXT_LEN * TEST_FONT_ADV * \
		       TEST_FONT_SCALE)) / 2U)
#define TEST_TEXT_Y 320U

static const uint8_t font_x[TEST_FONT_H] = {
	0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11,
};
static const uint8_t font_i[TEST_FONT_H] = {
	0x04, 0x00, 0x0C, 0x04, 0x04, 0x04, 0x0E,
};
static const uint8_t font_a[TEST_FONT_H] = {
	0x00, 0x00, 0x0E, 0x01, 0x0F, 0x11, 0x0F,
};
static const uint8_t font_o[TEST_FONT_H] = {
	0x00, 0x00, 0x0E, 0x11, 0x11, 0x11, 0x0E,
};
static const uint8_t font_W[TEST_FONT_H] = {
	0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11,
};
static const uint8_t font_u[TEST_FONT_H] = {
	0x00, 0x00, 0x11, 0x11, 0x11, 0x13, 0x0D,
};
static const uint8_t font_A[TEST_FONT_H] = {
	0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11,
};
static const uint8_t font_I[TEST_FONT_H] = {
	0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x1F,
};
static const uint8_t font_dash[TEST_FONT_H] = {
	0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00,
};
static const uint8_t font_V[TEST_FONT_H] = {
	0x11, 0x11, 0x11, 0x11, 0x0A, 0x0A, 0x04,
};
static const uint8_t font_2[TEST_FONT_H] = {
	0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F,
};

static const char test_text[] = "XiaoWuAI-V2";

static const uint8_t *test_font_glyph(char ch)
{
	switch (ch) {
	case 'X': return font_x;
	case 'i': return font_i;
	case 'a': return font_a;
	case 'o': return font_o;
	case 'W': return font_W;
	case 'u': return font_u;
	case 'A': return font_A;
	case 'I': return font_I;
	case '-': return font_dash;
	case 'V': return font_V;
	case '2': return font_2;
	default:  return NULL;
	}
}

static uint8_t test_color_at(uint32_t x, uint32_t y)
{
	static const uint8_t square_colors[TEST_SQUARE_COUNT] = {
		TEST_BLACK, TEST_WHITE, TEST_RED, TEST_YELLOW,
	};
	const uint32_t advance_px = TEST_FONT_ADV * TEST_FONT_SCALE;
	const uint32_t glyph_height = TEST_FONT_H * TEST_FONT_SCALE;

	for (uint32_t i = 0U; i < TEST_SQUARE_COUNT; i++) {
		const uint32_t x0 = TEST_SQUARE_X0 +
				    (i * (TEST_SQUARE_SIZE + TEST_SQUARE_GAP));
		const uint32_t x1 = x0 + TEST_SQUARE_SIZE;
		const uint32_t y0 = TEST_SQUARE_Y0;
		const uint32_t y1 = y0 + TEST_SQUARE_SIZE;

		if ((x >= x0) && (x < x1) && (y >= y0) && (y < y1)) {
			const bool border = (x == x0) || (x == (x1 - 1U)) ||
					    (y == y0) || (y == (y1 - 1U));

			return border ? TEST_BLACK : square_colors[i];
		}
	}

	if ((x >= TEST_TEXT_X) && (y >= TEST_TEXT_Y)) {
		const uint32_t lx = x - TEST_TEXT_X;
		const uint32_t ly = y - TEST_TEXT_Y;

		if ((ly < glyph_height) &&
		    (lx < (TEST_TEXT_LEN * advance_px))) {
			const uint32_t ci = lx / advance_px;

			if (ci < TEST_TEXT_LEN) {
				const uint32_t gx = (lx % advance_px) /
						    TEST_FONT_SCALE;
				const uint32_t gy = ly / TEST_FONT_SCALE;
				const uint8_t *glyph =
					test_font_glyph(test_text[ci]);

				if ((glyph != NULL) && (gx < TEST_FONT_W) &&
				    (gy < TEST_FONT_H) &&
				    (((glyph[gy] >> (TEST_FONT_W - 1U - gx)) &
				      0x01U) != 0U)) {
					return TEST_BLACK;
				}
			}
		}
	}

	return TEST_WHITE;
}

static void test_set_pixel(uint8_t *row, uint32_t x, uint8_t color)
{
	const size_t index = x / 4U;
	const uint8_t shift = 6U - ((x % 4U) * 2U);

	row[index] &= (uint8_t)~(0x03U << shift);
	row[index] |= (uint8_t)(color << shift);
}

int epd_154d_show_test_pattern(void)
{
	uint8_t row[EPD_154D_ROW_BYTES];
	int result;

	if (!epd_initialized) {
		return -ENODEV;
	}

	result = epd_154d_core_begin_image(&epd_core);
	if (result < 0) {
		return result;
	}

	for (uint32_t y = 0U; y < EPD_154D_HEIGHT; y++) {
		memset(row, 0x55, sizeof(row)); /* 0x55 = 全白 (01) */
		for (uint32_t x = 0U; x < EPD_154D_WIDTH; x++) {
			test_set_pixel(row, x, test_color_at(x, y));
		}
		result = epd_154d_core_write_row(&epd_core, (uint16_t)y, row,
						 sizeof(row));
		if (result < 0) {
			return result;
		}
	}

	return epd_154d_core_refresh(&epd_core);
}

#endif /* APP_FEATURE_SELF_TEST_PATTERN */

int epd_154d_write_row(uint16_t row, const uint8_t *data, size_t length)
{
	if (!epd_initialized) {
		return -ENODEV;
	}

	return epd_154d_core_write_row(&epd_core, row, data, length);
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
