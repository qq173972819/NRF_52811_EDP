/* SPDX-License-Identifier: Apache-2.0 */

#include "epd_154d_core.h"

#include <errno.h>

enum epd_154d_state {
	EPD_154D_STATE_UNINITIALIZED,
	EPD_154D_STATE_POWERED,
	EPD_154D_STATE_READY,
	EPD_154D_STATE_WRITING,
	EPD_154D_STATE_SLEEPING,
};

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

/* A0 复位：低有效脉冲（20ms 高 -> 40ms 低 -> 50ms 高），随后等 BUSY 释放 */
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

/* 部分窗 0x83：(x0,x1,y0,y1,mode)，y 为单行 */
static int set_row_window(struct epd_154d_core *core, uint16_t ys)
{
	const uint8_t data[9] = {
		0x00, 0x00,
		(uint8_t)((EPD_154D_WIDTH - 1U) >> 8),
		(uint8_t)((EPD_154D_WIDTH - 1U) & 0xFFU),
		(uint8_t)(ys >> 8), (uint8_t)(ys & 0xFFU),
		(uint8_t)(ys >> 8), (uint8_t)(ys & 0xFFU),
		0x01,
	};

	return write_command_data(core, 0x83, data, sizeof(data));
}

/* 180° 行变换：字节倒序 + 字节内 2bit 组倒序（与 moink row_mirror 一致） */
static void row_mirror(uint8_t *dst, const uint8_t *src, size_t row_bytes)
{
	for (size_t i = 0U; i < row_bytes; i++) {
		const uint8_t s = src[row_bytes - 1U - i];

		dst[i] = (uint8_t)(((s & 0x03U) << 6) | ((s & 0x0CU) << 2) |
				   ((s & 0x30U) >> 2) | ((s & 0xC0U) >> 6));
	}
}

int epd_154d_core_init(struct epd_154d_core *core,
			const struct epd_154d_bus *bus)
{
	static const uint8_t psr[] = { 0x0B };
	static const uint8_t tres[] = {
		(uint8_t)(EPD_154D_WIDTH >> 8),
		(uint8_t)(EPD_154D_WIDTH & 0xFFU),
		(uint8_t)(EPD_154D_HEIGHT >> 8),
		(uint8_t)(EPD_154D_HEIGHT & 0xFFU),
	};
	int result;

	if (core == NULL || !bus_is_valid(bus)) {
		return -EINVAL;
	}

	core->bus = *bus;
	core->state = EPD_154D_STATE_UNINITIALIZED;

	result = panel_reset(core);
	if (result < 0) {
		return result;
	}
	result = core->bus.wait_ready(10000, core->bus.context);
	if (result < 0) {
		return result;
	}
	core->bus.delay_ms(30, core->bus.context);

	result = write_command_data(core, 0x00, psr, sizeof(psr));
	if (result < 0) {
		return result;
	}
	result = write_command_data(core, 0x61, tres, sizeof(tres));
	if (result < 0) {
		return result;
	}
	result = core->bus.write_command(0x04, core->bus.context);
	if (result < 0) {
		return result;
	}
	core->state = EPD_154D_STATE_POWERED;
	result = core->bus.wait_ready(EPD_154D_BUSY_TIMEOUT_MS, core->bus.context);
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

	/* A0 每次写帧前重新上电（与参考 epd_write_frame_2bpp 一致） */
	result = core->bus.write_command(0x04, core->bus.context);
	if (result < 0) {
		return result;
	}
	result = core->bus.wait_ready(EPD_154D_BUSY_TIMEOUT_MS, core->bus.context);
	if (result < 0) {
		return result;
	}

	core->state = EPD_154D_STATE_WRITING;
	return 0;
}

int epd_154d_core_write_row(struct epd_154d_core *core, uint16_t row,
			    const uint8_t *data, size_t length)
{
	uint8_t mirrored[EPD_154D_ROW_BYTES];
	int16_t j;
	int ys;
	int result;

	if (core == NULL || data == NULL) {
		return -EINVAL;
	}
	if (core->state != EPD_154D_STATE_WRITING) {
		return -EPIPE;
	}
	if (row >= EPD_154D_ROWS || length != EPD_154D_ROW_BYTES) {
		return -EMSGSIZE;
	}

	/* 源缓存行 row（自上而下）对应写入序号 j = H-1-row（自下而上） */
	j = (int16_t)(EPD_154D_HEIGHT - 1U - row);
	if (j < (int16_t)(EPD_154D_HEIGHT / 2U)) {
		ys = j * 2;
	} else {
		ys = 2 * ((int16_t)EPD_154D_HEIGHT - j) - 1; /* lower_y_base = -1 */
	}
	if (ys < 0) {
		ys = 0;
	}
	if (ys > (int16_t)(EPD_154D_HEIGHT - 1U)) {
		ys = (int16_t)(EPD_154D_HEIGHT - 1U);
	}

	result = set_row_window(core, (uint16_t)ys);
	if (result < 0) {
		return result;
	}
	result = core->bus.write_command(0x10, core->bus.context);
	if (result < 0) {
		return result;
	}

	row_mirror(mirrored, data, EPD_154D_ROW_BYTES);
	return core->bus.write_data(mirrored, EPD_154D_ROW_BYTES,
				    core->bus.context);
}

int epd_154d_core_refresh(struct epd_154d_core *core)
{
	static const uint8_t refresh_data = 0x00;
	static const uint8_t window_all[9] = {
		0x00, 0x00,
		(uint8_t)((EPD_154D_WIDTH - 1U) >> 8),
		(uint8_t)((EPD_154D_WIDTH - 1U) & 0xFFU),
		0x00, 0x00,
		(uint8_t)((EPD_154D_HEIGHT - 1U) >> 8),
		(uint8_t)((EPD_154D_HEIGHT - 1U) & 0xFFU),
		0x01,
	};
	int result;

	if (core == NULL) {
		return -EINVAL;
	}
	if (core->state != EPD_154D_STATE_WRITING) {
		return -EPIPE;
	}

	/* 刷新前把窗开到整屏，再 0x12 触发显示（与参考 epd_cycle 一致） */
	result = write_command_data(core, 0x83, window_all, sizeof(window_all));
	if (result < 0) {
		return result;
	}
	result = write_command_data(core, 0x12, &refresh_data, 1);
	if (result < 0) {
		return result;
	}
	result = core->bus.wait_ready(EPD_154D_BUSY_TIMEOUT_MS, core->bus.context);
	if (result < 0) {
		return result;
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
