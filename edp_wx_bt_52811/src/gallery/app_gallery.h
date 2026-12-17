/* SPDX-License-Identifier: Apache-2.0 */
/*
 * 图库存储：把多张 200x200 四色图（每张 10000 B）存入 Flash 的
 * gallery-storage 分区，并掉电保存元数据（模式/数量/当前位置/轮播间隔）。
 *
 * 分区布局（96 KiB = 24 页 x 4096 B）：
 *   页 0 / 页 1  元数据 A / B（双备份，选 CRC32 有效且 seq 较新者）
 *   页 2..23     5 个图槽，每槽 3 页 = 12288 B（前 10000 B 有效）
 *
 * 元数据 A/B 轮流写入：写新页 -> 校验 -> 旧页保留，避免掉电时破坏唯一副本。
 */

#ifndef APP_GALLERY_H_
#define APP_GALLERY_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define APP_GALLERY_MAX_IMAGES 5U
#define APP_GALLERY_IMAGE_BYTES 10000U
#define APP_GALLERY_SLOT_BYTES  12288U /* 3 flash pages,页对齐 */

/* 图库命令（0x50..0x5F，避开 0x00..0x44 现有/OTA 命令） */
#define APP_GALLERY_CMD_QUERY        0x50U /* 查询图库状态 -> 0xB2 响应 */
#define APP_GALLERY_CMD_SET_MODE     0x51U /* [mode:1] 0=单图 1=轮播 */
#define APP_GALLERY_CMD_SET_INTERVAL 0x52U /* [minutes:1] 轮播间隔 */
#define APP_GALLERY_CMD_SET_CURRENT  0x53U /* [index:1] 设置当前播放位置 */
#define APP_GALLERY_CMD_WRITE_BEGIN  0x54U /* [index:1] 开始写图槽（擦除） */
#define APP_GALLERY_CMD_WRITE_BLOCK  0x55U /* [index:1][off:2 LE][crc16:2 LE][data...] */
#define APP_GALLERY_CMD_WRITE_END    0x56U /* [index:1] 提交图槽（校验长度） */
#define APP_GALLERY_CMD_ERASE_ALL    0x57U /* 清空图库 */

/* 图库响应（经 TX/RX notify） */
#define APP_GALLERY_RSP_STATUS 0xB2U
/* [0xB2][mode][count][current][interval_min][valid_mask][reserved] */

/* 模式 */
#define APP_GALLERY_MODE_SINGLE    0U
#define APP_GALLERY_MODE_CAROUSEL  1U

/* 查询结果 */
struct app_gallery_info {
	uint8_t mode;
	uint8_t count;
	uint8_t current;
	uint8_t interval_min;
	uint8_t valid_mask;
};

int  app_gallery_init(void);
int  app_gallery_get_info(struct app_gallery_info *info);
int  app_gallery_set_mode(uint8_t mode);
int  app_gallery_set_interval(uint8_t minutes);
int  app_gallery_set_current(uint8_t index);
bool app_gallery_is_valid(uint8_t index);

/* 把图槽 index 读出并通过 EPD 刷新显示；返回 0 成功 */
int  app_gallery_show_image(uint8_t index);

/* 轮播：推进到下一张有效图、保存位置并刷新；返回新的 index 或负值 */
int  app_gallery_show_next(void);

/* BLE RX 分流入口：返回 true 表示命令已由图库处理 */
bool app_gallery_handle_rx(const uint8_t *packet, size_t length);

/* 设 ACK 通知回调（由 BLE 层注入） */
typedef void (*app_gallery_notify_cb)(const uint8_t *data, size_t length);
void app_gallery_set_notify(app_gallery_notify_cb cb);

/* 图库配置/图片变更回调（由电源层注册，用于重启轮播定时器）。
 * 在模式、间隔、当前位置、图片内容发生变化时触发。
 */
typedef void (*app_gallery_changed_cb)(void);
void app_gallery_set_changed_cb(app_gallery_changed_cb cb);

#ifdef __cplusplus
}
#endif

#endif /* APP_GALLERY_H_ */
