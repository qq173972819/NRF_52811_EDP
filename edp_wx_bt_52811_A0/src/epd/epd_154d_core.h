/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 华为 nova14 拆机屏 A0（JDY79668 / EPD_PANEL_75_JDY79668）驱动核心。
 * 768x552 四色 2bpp，整帧 105984 字节远超 nRF52 RAM，因此按行流式写入：
 *   网页按行分块（每行 192 字节），块号即行号 0..551；
 *   设备端收到一行就按 A0 的隔行半屏窗口映射 + 行镜像直接写屏。
 * 参考：inksight epd_driver.cpp (JDY79668)、moink src/epd_drv.c (EPD_PANEL_A0)、
 *       屏幕修改适配驱动/epd7in3g-A0.cpp。BUSY 低有效。
 */
#ifndef EPD_154D_CORE_H_
#define EPD_154D_CORE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef EPD_154D_WIDTH
#define EPD_154D_WIDTH		768U
#endif
#ifndef EPD_154D_HEIGHT
#define EPD_154D_HEIGHT		552U
#endif
#ifndef EPD_154D_ROW_BYTES
#define EPD_154D_ROW_BYTES	(EPD_154D_WIDTH / 4U)			/* 192 */
#endif
#define EPD_154D_IMAGE_BYTES	(EPD_154D_ROW_BYTES * EPD_154D_HEIGHT)	/* 105984 */
#ifndef EPD_154D_ROWS
#define EPD_154D_ROWS		EPD_154D_HEIGHT
#endif
#define EPD_154D_BUSY_TIMEOUT_MS	60000

struct epd_154d_bus {
	int (*reset)(bool asserted, void *context);
	int (*write_command)(uint8_t command, void *context);
	int (*write_data)(const uint8_t *data, size_t length, void *context);
	int (*wait_ready)(int32_t timeout_ms, void *context);
	void (*delay_ms)(int32_t delay_ms, void *context);
	void *context;
};

struct epd_154d_core {
	struct epd_154d_bus bus;
	uint8_t state;
};

int epd_154d_core_init(struct epd_154d_core *core,
			const struct epd_154d_bus *bus);
int epd_154d_core_begin_image(struct epd_154d_core *core);
/* row: 源缓存行号 0..551（自上而下）；data: 192 字节，驱动内部做 180° 镜像后写出 */
int epd_154d_core_write_row(struct epd_154d_core *core, uint16_t row,
			    const uint8_t *data, size_t length);
int epd_154d_core_refresh(struct epd_154d_core *core);
int epd_154d_core_sleep(struct epd_154d_core *core);

#ifdef __cplusplus
}
#endif

#endif /* EPD_154D_CORE_H_ */
