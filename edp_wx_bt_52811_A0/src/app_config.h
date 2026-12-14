/* SPDX-License-Identifier: Apache-2.0 */

#ifndef APP_CONFIG_H_
#define APP_CONFIG_H_

/* ==========================================================================
 * 功能开关：改成 1 开启 / 0 关闭，保存后重新编译即可生效。
 * 也可用编译器 -D 参数覆盖，无需改本文件。
 * ========================================================================== */

/* 上电自检图：白底 + 黑白红黄四色块 + 文字，验证 EPD 初始化/写行/刷新链路。
 * 1 = 上电刷一次测试图并 LED 快闪 3 下；0 = 上电不刷屏，保持上次画面。 */
#ifndef APP_FEATURE_SELF_TEST_PATTERN
#define APP_FEATURE_SELF_TEST_PATTERN 1
#endif

/* 5 分钟后自动关闭 BLE 并进入 System OFF（按 P0.21 nRESET 复位重新计时）。
 * 1 = 启用自动关机；0 = 不自动关机，设备持续广播。 */
#ifndef APP_FEATURE_AUTO_POWER_OFF
#define APP_FEATURE_AUTO_POWER_OFF 1
#endif

/* Auto power-off power policy: 5 minutes after boot the firmware stops BLE
 * and enters System OFF. P0.21 is the nRESET input, so pressing the button
 * performs a full reset and starts a fresh 5-minute window.
 */
#define POWER_MODE_AUTO_SYSTEM_OFF 0

#ifndef APP_POWER_MODE
#define APP_POWER_MODE POWER_MODE_AUTO_SYSTEM_OFF
#endif

/* Fixed deadline from boot; BLE activity does not restart this timer. */
#ifndef POWER_AUTO_OFF_TIMEOUT_MS
#define POWER_AUTO_OFF_TIMEOUT_MS (5U * 60U * 1000U)
#endif

/* Grace period after disconnect/stop before asserting System OFF. */
#ifndef POWER_SYSTEM_OFF_SETTLE_MS
#define POWER_SYSTEM_OFF_SETTLE_MS 100U
#endif

#ifndef APP_BLE_DEVICE_NAME
#define APP_BLE_DEVICE_NAME "NRF52811-EPD"
#endif

#ifndef BLE_SLOW_ADV_INTERVAL_MS
#define BLE_SLOW_ADV_INTERVAL_MS 2000
#endif

#ifndef BLE_ACTIVE_ADV_INTERVAL_MS
#define BLE_ACTIVE_ADV_INTERVAL_MS 500
#endif

#ifndef BLE_IDLE_DISCONNECT_MS
#define BLE_IDLE_DISCONNECT_MS 30000
#endif

#ifndef BATTERY_LOW_THRESHOLD_MV
#define BATTERY_LOW_THRESHOLD_MV 2600
#endif

#ifndef BATTERY_LOW_HYSTERESIS_MV
#define BATTERY_LOW_HYSTERESIS_MV 100
#endif

#ifndef BATTERY_SAMPLE_INTERVAL_MS
#define BATTERY_SAMPLE_INTERVAL_MS 60000
#endif

#ifndef BATTERY_LOW_ALERT_INTERVAL_MS
#define BATTERY_LOW_ALERT_INTERVAL_MS 60000
#endif

/* Slow blink while BLE data is being received (non-blocking work item).
 * 500 ms 翻转 = 约 1 Hz，视觉上为"慢闪"（与刷新完成的 120 ms 快闪区分）。
 */
#ifndef LED_RX_BLINK_INTERVAL_MS
#define LED_RX_BLINK_INTERVAL_MS 500
#endif

/* Power-on LED: on once for 1 s then off. */
#ifndef LED_BOOT_ONCE_ON_MS
#define LED_BOOT_ONCE_ON_MS 1000
#endif

/* Fast-blink pattern timing (refresh done: 3 blinks then off). */
#ifndef LED_FLASH_ON_MS
#define LED_FLASH_ON_MS 120
#endif

#ifndef LED_FLASH_OFF_MS
#define LED_FLASH_OFF_MS 120
#endif

#ifndef LED_FLASH_COUNT         
#define LED_FLASH_COUNT 3
#endif

#ifndef LED_LOW_SHORT_ON_MS       
#define LED_LOW_SHORT_ON_MS 100
#endif

#ifndef LED_LOW_SHORT_OFF_MS
#define LED_LOW_SHORT_OFF_MS 100
#endif

#ifndef LED_LOW_LONG_ON_MS
#define LED_LOW_LONG_ON_MS 500
#endif

#ifndef EPD_BUSY_TIMEOUT_MS
#define EPD_BUSY_TIMEOUT_MS 30000
#endif

#endif /* APP_CONFIG_H_ */
