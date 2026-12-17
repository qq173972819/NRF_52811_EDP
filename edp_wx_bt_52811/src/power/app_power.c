/* SPDX-License-Identifier: Apache-2.0 */

#include "power/app_power.h"

#include <errno.h>
#include <stdint.h>

#include <hal/nrf_power.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "app_config.h"
#include "ble/app_ble_epd.h"
#include "led/app_led.h"

#ifdef CONFIG_APP_GALLERY
#include "gallery/app_gallery.h"
#endif

LOG_MODULE_REGISTER(app_power, CONFIG_LOG_DEFAULT_LEVEL);

static void idle_disconnect_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(idle_disconnect_work,
			      idle_disconnect_work_handler);

static void auto_off_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(auto_off_work, auto_off_work_handler);

static struct k_spinlock power_lock;
static bool power_initialized;
static bool shutdown_pending;

static bool power_is_active(void)
{
	k_spinlock_key_t key = k_spin_lock(&power_lock);
	const bool active = power_initialized;

	k_spin_unlock(&power_lock, key);
	return active;
}

static void set_shutdown_pending(void)
{
	k_spinlock_key_t key = k_spin_lock(&power_lock);

	shutdown_pending = true;
	k_spin_unlock(&power_lock, key);
}

static void idle_disconnect_work_handler(struct k_work *work)
{
	(void)work;
	if (power_is_active() && !app_power_shutdown_pending()) {
		app_ble_epd_disconnect();
	}
}

#ifdef CONFIG_APP_GALLERY
static void carousel_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(carousel_work, carousel_work_handler);

/* 轮播低功耗循环：RTC 定时唤醒 -> 读下一张刷屏 -> 保存位置 -> 继续睡眠。
 * System OFF 无 RTC 无法定时，因此轮播态用 System ON 的 k_sleep：
 * CPU 与 BLE 均空闲，仅低频 RTC 保持运行，功耗远低于正常广播态。
 *
 * 定时器从上电/配置生效起就开始计时（不再等 5 分钟自动关机），
 * 这样设 1 分钟就能每 1 分钟切图；5 分钟后只关 BLE，不打断这个循环。
 */
static void carousel_work_handler(struct k_work *work)
{
	struct app_gallery_info info;
	int next;

	ARG_UNUSED(work);

	if (app_gallery_get_info(&info) < 0) {
		return;
	}
	if (info.mode != APP_GALLERY_MODE_CAROUSEL || info.count == 0U ||
	    info.interval_min == 0U) {
		LOG_INF("carousels disabled (mode=%u count=%u)",
			info.mode, info.count);
		return;
	}

	next = app_gallery_show_next();
	if (next >= 0) {
		app_led_refresh_flash();
		LOG_INF("carousel: showing image %d, next in %u min",
			next, info.interval_min);
	} else {
		LOG_ERR("carousel: show next failed: %d", next);
	}

	(void)k_work_reschedule(&carousel_work,
				K_MSEC((uint32_t)info.interval_min * 60U * 1000U));
}

/* 按当前图库配置重排轮播定时器：轮播有效时启动/重启，否则取消。
 * 上传一张、跳转、改模式/间隔都会调用，确保计时从最后一次操作算起。
 */
static void carousel_rearm(void)
{
	struct app_gallery_info info;

	if (!power_is_active() || app_power_shutdown_pending()) {
		return;
	}
	if (app_gallery_get_info(&info) < 0) {
		return;
	}
	if (info.mode == APP_GALLERY_MODE_CAROUSEL && info.count > 0U &&
	    info.interval_min > 0U) {
		(void)k_work_reschedule(
			&carousel_work,
			K_MSEC((uint32_t)info.interval_min * 60U * 1000U));
		LOG_INF("Carousel rearmed: every %u min", info.interval_min);
	} else {
		(void)k_work_cancel_delayable(&carousel_work);
		LOG_INF("Carousel stopped (mode=%u count=%u)",
			info.mode, info.count);
	}
}

/* 图库内容/配置变化时由 app_gallery 调用 */
static void gallery_changed_handler(void)
{
	carousel_rearm();
}
#endif /* CONFIG_APP_GALLERY */

static void auto_off_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	/* Must be set before disconnect: the BLE disconnect callback would
	 * otherwise restart advertising while we are shutting down.
	 */
	set_shutdown_pending();
	LOG_INF("Auto power-off: %u ms elapsed, stopping BLE",
		POWER_AUTO_OFF_TIMEOUT_MS);

	(void)k_work_cancel_delayable(&idle_disconnect_work);
	app_ble_epd_stop();
	app_ble_epd_disconnect();
	app_led_force_off();

	/* Give the controller a moment to finish disconnect/stop before
	 * cutting all clocks in System OFF.
	 */
	k_msleep(POWER_SYSTEM_OFF_SETTLE_MS);

#ifdef CONFIG_APP_GALLERY
	{
		struct app_gallery_info info;

		if (app_gallery_get_info(&info) == 0 &&
		    info.mode == APP_GALLERY_MODE_CAROUSEL &&
		    info.count > 0U && info.interval_min > 0U) {
			/* 轮播定时器已由上电/配置时启动，这里只关 BLE，
			 * 不重新计时也不进 System OFF（后者没有 RTC）。
			 */
			LOG_INF("Carousel mode: BLE off, RTC timer keeps running");
			return;
		}
	}
#endif

	LOG_INF("Entering System OFF; wake with P0.21 nRESET reset");
	nrf_power_system_off(NRF_POWER);

	/* Should never return. */
}

int app_power_init(void)
{
	k_spinlock_key_t key;
	uint32_t interval_ms = BLE_SLOW_ADV_INTERVAL_MS;
	int result;

	key = k_spin_lock(&power_lock);
	if (power_initialized) {
		k_spin_unlock(&power_lock, key);
		return 0;
	}
	k_spin_unlock(&power_lock, key);

	/* Start BLE immediately; the fixed deadline is armed below and is
	 * intentionally independent of connection/transfer activity.
	 */
	result = app_ble_epd_start_advertising(interval_ms);
	if (result < 0) {
		return result;
	}

	key = k_spin_lock(&power_lock);
	power_initialized = true;
	shutdown_pending = false;
	k_spin_unlock(&power_lock, key);

	result = k_work_reschedule(&auto_off_work,
				   K_MSEC(POWER_AUTO_OFF_TIMEOUT_MS));
	if (result < 0) {
		LOG_ERR("Auto power-off timer start failed: %d", result);
		return result;
	}

	LOG_INF("Auto power-off armed: %u ms", POWER_AUTO_OFF_TIMEOUT_MS);

#ifdef CONFIG_APP_GALLERY
	/* 上电即按保存的间隔启动轮播；后续图库操作通过回调重排定时器 */
	app_gallery_set_changed_cb(gallery_changed_handler);
	carousel_rearm();
#endif
	return 0;
}

static void handle_transfer_end(void)
{
	if (power_is_active() && !app_power_shutdown_pending()) {
		(void)k_work_reschedule(&idle_disconnect_work,
					K_MSEC(BLE_IDLE_DISCONNECT_MS));
	}
}

void app_power_transfer_finished(void)
{
	handle_transfer_end();
}

void app_power_transfer_failed(void)
{
	handle_transfer_end();
}

bool app_power_shutdown_pending(void)
{
	k_spinlock_key_t key = k_spin_lock(&power_lock);
	const bool pending = shutdown_pending;

	k_spin_unlock(&power_lock, key);
	return pending;
}
