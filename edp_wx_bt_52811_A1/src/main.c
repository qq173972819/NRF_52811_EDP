/* SPDX-License-Identifier: Apache-2.0 */

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <hal/nrf_power.h>

#include "battery/app_battery.h"
#include "ble/app_ble_epd.h"
#include "epd/epd_154d.h"
#include "led/app_led.h"
#include "power/app_power.h"

#include "app_config.h"

LOG_MODULE_REGISTER(main, CONFIG_LOG_DEFAULT_LEVEL);

int main(void)
{
	int err;
	uint32_t resetreas = NRF_POWER->RESETREAS;

	/* 记录本次启动原因（POWER/RESET 等位），用于区分异常复位重启
	 * 与日志阻塞/卡死：若 RTT 再次出现 boot 输出则说明设备复位过。
	 */
	NRF_POWER->RESETREAS = resetreas; /* 写 1 清除 */
	LOG_INF("RESETREAS=0x%08x", resetreas);

	err = app_led_init();
	if (err != 0) {
		LOG_ERR("LED init failed: %d", err);
		return err;
	}

	err = app_battery_init();
	if (err != 0) {
		LOG_ERR("Battery init failed: %d", err);
		return err;
	}

	/* 蓝牙上电即启动：设备一上电就能被发现/连接 */
	err = app_ble_epd_init();
	if (err != 0) {
		LOG_ERR("BLE init failed: %d", err);
		return err;
	}

	err = epd_154d_init();
	if (err != 0) {
		LOG_ERR("EPD init failed: %d", err);
		return err;
	}

#if APP_FEATURE_SELF_TEST_PATTERN
	/* 上电自检图：验证 EPD 驱动初始化/写行/刷新全链路是否正常 */
	LOG_INF("EPD self-test pattern...");
	err = epd_154d_show_test_pattern();
	if (err != 0) {
		LOG_ERR("EPD self-test failed: %d", err);
	} else {
		LOG_INF("EPD self-test done");
		app_led_refresh_flash();
	}
#endif

	err = app_power_init();
	if (err != 0) {
		LOG_ERR("Power init failed: %d", err);
		return err;
	}

	/* APP_FEATURE_AUTO_POWER_OFF=1 时 app_power_init() 启动 5 分钟自动
	 * 关机定时器；按 P0.21 nRESET 复位后重新计时。=0 时不自动关机。
	 */
	while (true) {
		k_sleep(K_FOREVER);
	}
	return 0;
}
