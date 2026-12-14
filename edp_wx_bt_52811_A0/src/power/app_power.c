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

LOG_MODULE_REGISTER(app_power, CONFIG_LOG_DEFAULT_LEVEL);

static void idle_disconnect_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(idle_disconnect_work,
			      idle_disconnect_work_handler);

#if APP_FEATURE_AUTO_POWER_OFF
static void auto_off_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(auto_off_work, auto_off_work_handler);
#endif

static struct k_spinlock power_lock;
static bool power_initialized;
#if APP_FEATURE_AUTO_POWER_OFF
static bool shutdown_pending;
#endif

static bool power_is_active(void)
{
	k_spinlock_key_t key = k_spin_lock(&power_lock);
	const bool active = power_initialized;

	k_spin_unlock(&power_lock, key);
	return active;
}

#if APP_FEATURE_AUTO_POWER_OFF
static void set_shutdown_pending(void)
{
	k_spinlock_key_t key = k_spin_lock(&power_lock);

	shutdown_pending = true;
	k_spin_unlock(&power_lock, key);
}
#endif

static void idle_disconnect_work_handler(struct k_work *work)
{
	(void)work;
	if (power_is_active() && !app_power_shutdown_pending()) {
		app_ble_epd_disconnect();
	}
}

#if APP_FEATURE_AUTO_POWER_OFF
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

	LOG_INF("Entering System OFF; wake with P0.21 nRESET reset");
	nrf_power_system_off(NRF_POWER);

	/* Should never return. */
}
#endif /* APP_FEATURE_AUTO_POWER_OFF */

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
#if APP_FEATURE_AUTO_POWER_OFF
	shutdown_pending = false;
#endif
	k_spin_unlock(&power_lock, key);

#if APP_FEATURE_AUTO_POWER_OFF
	result = k_work_reschedule(&auto_off_work,
				   K_MSEC(POWER_AUTO_OFF_TIMEOUT_MS));
	if (result < 0) {
		LOG_ERR("Auto power-off timer start failed: %d", result);
		return result;
	}

	LOG_INF("Auto power-off armed: %u ms", POWER_AUTO_OFF_TIMEOUT_MS);
#else
	LOG_INF("Auto power-off disabled (APP_FEATURE_AUTO_POWER_OFF=0)");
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
#if APP_FEATURE_AUTO_POWER_OFF
	k_spinlock_key_t key = k_spin_lock(&power_lock);
	const bool pending = shutdown_pending;

	k_spin_unlock(&power_lock, key);
	return pending;
#else
	return false;
#endif
}
