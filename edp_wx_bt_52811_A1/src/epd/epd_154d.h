/* SPDX-License-Identifier: Apache-2.0 */

#ifndef EPD_154D_H_
#define EPD_154D_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 华为 A0 拆机屏：768x552 四色 2bpp */
#define EPD_154D_WIDTH 768
#define EPD_154D_HEIGHT 552
#define EPD_154D_ROW_BYTES 192
#define EPD_154D_ROWS 552
#define EPD_154D_FRAME_BYTES (EPD_154D_ROWS * EPD_154D_ROW_BYTES)

int epd_154d_init(void);
#if APP_FEATURE_SELF_TEST_PATTERN
/* 上电自检图：白底 + 上排黑白红黄四色块 + 下方黑色 XiaoWuAI-V2 文字。
 * 逐行生成 192B 写入，不占用整帧缓冲。 */
int epd_154d_show_test_pattern(void);
#endif /* APP_FEATURE_SELF_TEST_PATTERN */
int epd_154d_begin_image(void);
int epd_154d_write_row(uint16_t row, const uint8_t *data, size_t length);
int epd_154d_refresh(void);
int epd_154d_abort(void);

#ifdef __cplusplus
}
#endif

#endif /* EPD_154D_H_ */
