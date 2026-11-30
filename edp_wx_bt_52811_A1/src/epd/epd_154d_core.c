/* SPDX-License-Identifier: Apache-2.0 */

#include "epd_154d_core.h"

#include <errno.h>
#include <zephyr/kernel.h>

enum epd_154d_state {
	EPD_154D_STATE_UNINITIALIZED,
	EPD_154D_STATE_READY,
	EPD_154D_STATE_WRITING,
	EPD_154D_STATE_SLEEPING,
};

/* A1 面板侧门数：比可见 552 多扫 48 条栅极（落在不可见边框区） */
#define EPD_A1_GATES 600U
#define EPD_A1_BUSY_LONG_MS 180000

static int write_command_data(struct epd_154d_core *core, uint8_t command,
			      const uint8_t *data, size_t length)
{
	int result = core->bus.write_command(command, core->bus.context);

	if (result < 0) {
		return result;
	}

	if (length == 0U) {
		return 0;
	}

	return core->bus.write_data(data, length, core->bus.context);
}

static bool bus_is_valid(const struct epd_154d_bus *bus)
{
	return bus != NULL && bus->reset != NULL && bus->write_command != NULL &&
	       bus->write_data != NULL && bus->wait_ready != NULL &&
	       bus->delay_ms != NULL;
}

static int panel_reset(struct epd_154d_core *core)
{
	int result;

	core->bus.delay_ms(20, core->bus.context);
	result = core->bus.reset(true, core->bus.context);
	if (result < 0) {
		return result;
	}
	core->bus.delay_ms(40, core->bus.context);

	result = core->bus.reset(false, core->bus.context);
	if (result < 0) {
		return result;
	}
	core->bus.delay_ms(50, core->bus.context);

	return 0;
}

/* 整窗 0x83 */
static int set_full_window(struct epd_154d_core *core, uint16_t x1, uint16_t y1)
{
	const uint8_t data[9] = {
		0x00, 0x00,
		(uint8_t)(x1 >> 8), (uint8_t)(x1 & 0xFFU),
		0x00, 0x00,
		(uint8_t)(y1 >> 8), (uint8_t)(y1 & 0xFFU),
		0x01,
	};

	return write_command_data(core, 0x83, data, sizeof(data));
}

/* A1 长初始化序列：1:1 移植自 moink epd_panel_init_a1 */
static int panel_init_a1(struct epd_154d_core *core)
{
	static const uint8_t d_aa[] = { 0x49, 0x55, 0x20, 0x08, 0x09, 0x18 };
	static const uint8_t d_01[] = { 0x3F };
	static const uint8_t d_00[] = { 0x4B, 0x69 };
	static const uint8_t d_05[] = { 0x40, 0x1F, 0x1F, 0x2C };
	static const uint8_t d_08[] = { 0x6F, 0x1F, 0x1F, 0x22 };
	static const uint8_t d_06[] = { 0x6F, 0x1F, 0x14, 0x14 };
	static const uint8_t d_03[] = { 0x00, 0x54, 0x00, 0x44 };
	static const uint8_t d_60[] = { 0x02, 0x00 };
	static const uint8_t d_30[] = { 0x08 };
	static const uint8_t d_50[] = { 0x3F };
	static const uint8_t d_61[] = {
		(uint8_t)(EPD_154D_WIDTH >> 8),
		(uint8_t)(EPD_154D_WIDTH & 0xFFU),
		(uint8_t)(EPD_A1_GATES >> 8),
		(uint8_t)(EPD_A1_GATES & 0xFFU),
	};
	static const uint8_t d_65[] = { 0x10, 0x00, 0x20, 0x00 };
	static const uint8_t d_e3[] = { 0x2F };
	static const uint8_t d_84[] = { 0x01 };
	int result;

#define EPD_INIT(c, d)                                                        \
	do {                                                                      \
		result = write_command_data(core, (c), (d), sizeof(d));             \
		if (result < 0) {                                                  \
			return result;                                                \
		}                                                                  \
	} while (0)

	result = panel_reset(core);
	if (result < 0) {
		return result;
	}
	result = core->bus.wait_ready(EPD_A1_BUSY_LONG_MS, core->bus.context);
	if (result < 0) {
		return result;
	}
	core->bus.delay_ms(30, core->bus.context);

	EPD_INIT(0xAA, d_aa);
	EPD_INIT(0x01, d_01);
	EPD_INIT(0x00, d_00);
	EPD_INIT(0x05, d_05);
	EPD_INIT(0x08, d_08);
	EPD_INIT(0x06, d_06);
	EPD_INIT(0x03, d_03);
	EPD_INIT(0x60, d_60);
	EPD_INIT(0x30, d_30);
	EPD_INIT(0x50, d_50);
	EPD_INIT(0x61, d_61);
	EPD_INIT(0x65, d_65);
	EPD_INIT(0xE3, d_e3);
	EPD_INIT(0x84, d_84);

#undef EPD_INIT

	result = set_full_window(core, EPD_154D_WIDTH - 1U, EPD_A1_GATES - 1U);
	if (result < 0) {
		return result;
	}
	result = core->bus.write_command(0x04, core->bus.context);
	if (result < 0) {
		return result;
	}
	return core->bus.wait_ready(EPD_A1_BUSY_LONG_MS, core->bus.context);
}

int epd_154d_core_init(struct epd_154d_core *core,
			const struct epd_154d_bus *bus)
{
	int result;

	if (core == NULL || !bus_is_valid(bus)) {
		return -EINVAL;
	}

	core->bus = *bus;
	core->state = EPD_154D_STATE_UNINITIALIZED;

	result = panel_init_a1(core);
	if (result < 0) {
		return result;
	}

	core->state = EPD_154D_STATE_READY;
	return 0;
}

int epd_154d_core_begin_image(struct epd_154d_core *core)
{
	int result;

	if (core == NULL) {
		return -EINVAL;
	}
	if (core->state != EPD_154D_STATE_READY) {
		return -EPIPE;
	}

	/* A1 顺序直写：上电 -> 整窗 -> 0x10，之后连续写各行 */
	result = core->bus.write_command(0x04, core->bus.context);
	if (result < 0) {
		return result;
	}
	result = core->bus.wait_ready(EPD_154D_BUSY_TIMEOUT_MS, core->bus.context);
	if (result < 0) {
		return result;
	}
	result = set_full_window(core, EPD_154D_WIDTH - 1U,
				 EPD_154D_HEIGHT - 1U);
	if (result < 0) {
		return result;
	}
	result = core->bus.write_command(0x10, core->bus.context);
	if (result < 0) {
		return result;
	}

	core->state = EPD_154D_STATE_WRITING;
	return 0;
}

int epd_154d_core_write_row(struct epd_154d_core *core, uint16_t row,
			    const uint8_t *data, size_t length)
{
	if (core == NULL || data == NULL) {
		return -EINVAL;
	}
	if (core->state != EPD_154D_STATE_WRITING) {
		return -EPIPE;
	}
	if (row >= EPD_154D_ROWS || length != EPD_154D_ROW_BYTES) {
		return -EMSGSIZE;
	}

	/* A1 实测面板扫描方向与源缓存一致：整窗顺序写，禁止再做行镜像，
	 * 否则方块顺序与字符会整体左右反转（黑白红黄 -> 黄红白黑）。 */
	(void)row;
	return core->bus.write_data(data, EPD_154D_ROW_BYTES,
				    core->bus.context);
}

int epd_154d_core_refresh(struct epd_154d_core *core)
{
	static const uint8_t refresh_data = 0x00;
	int64_t start_ms;
	int result;

	if (core == NULL) {
		return -EINVAL;
	}
	if (core->state != EPD_154D_STATE_WRITING) {
		return -EPIPE;
	}

	result = write_command_data(core, 0x12, &refresh_data, 1);
	if (result < 0) {
		return result;
	}

	/* A1 已知会在 0x12 后假释放 BUSY：若在 250ms 内释放，补 14s 固定等待 */
	start_ms = k_uptime_get();
	result = core->bus.wait_ready(EPD_A1_BUSY_LONG_MS, core->bus.context);
	if (result < 0) {
		return result;
	}
	if ((k_uptime_get() - start_ms) < 250) {
		core->bus.delay_ms(14000, core->bus.context);
	} else {
		core->bus.delay_ms(500, core->bus.context);
	}

	core->state = EPD_154D_STATE_READY;
	return 0;
}

int epd_154d_core_sleep(struct epd_154d_core *core)
{
	static const uint8_t power_off_data = 0x00;
	static const uint8_t deep_sleep_key = 0xa5;
	int result;

	if (core == NULL) {
		return -EINVAL;
	}
	if (core->state != EPD_154D_STATE_READY &&
	    core->state != EPD_154D_STATE_WRITING) {
		return -EPIPE;
	}

	result = write_command_data(core, 0x02, &power_off_data, 1);
	if (result < 0) {
		return result;
	}
	result = core->bus.wait_ready(EPD_154D_BUSY_TIMEOUT_MS, core->bus.context);
	if (result < 0) {
		return result;
	}
	result = write_command_data(core, 0x07, &deep_sleep_key, 1);
	if (result < 0) {
		return result;
	}
	core->bus.delay_ms(200, core->bus.context);

	core->state = EPD_154D_STATE_SLEEPING;
	return 0;
}
