/* SPDX-License-Identifier: Apache-2.0 */

#include "app_ota.h"

#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include <zephyr/bluetooth/conn.h>
#include <zephyr/dfu/mcuboot.h>
#include <zephyr/drivers/flash.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/crc.h>
#include <zephyr/sys/reboot.h>

#include "protocol/epd_protocol.h"

LOG_MODULE_REGISTER(app_ota, CONFIG_LOG_DEFAULT_LEVEL);

#define OTA_STATE_IDLE 0U
#define OTA_STATE_ERASING 1U
#define OTA_STATE_RECEIVING 2U
#define OTA_STATE_APPLYING 3U
#define OTA_STATE_ERROR 4U

#define OTA_RESULT_OK 0U
#define OTA_RESULT_BAD_LENGTH 1U
#define OTA_RESULT_BAD_STATE 2U
#define OTA_RESULT_CRC_ERROR 3U
#define OTA_RESULT_FLASH_ERROR 4U
#define OTA_RESULT_BUSY 5U
#define OTA_RESULT_VERIFY_ERROR 6U
#define OTA_RESULT_BAD_HEADER 7U

/* MCUboot image header magic, stored little-endian as 3d b8 f3 96. */
#define MCUBOOT_HEADER_MAGIC 0x96f3b83dU

#define OTA_ACK_OK 0x01U
#define OTA_ACK_CRC_ERROR 0x02U
#define OTA_ACK_DUPLICATE 0x03U
#define OTA_ACK_BAD_STATE 0x04U
#define OTA_ACK_FLASH_ERROR 0x05U

#define OTA_BLOCK_WITH_CRC_MAX (APP_OTA_BLOCK_PAYLOAD_MAX + 2U)
#define OTA_MAX_BLOCKS 1024U
#define OTA_BITMAP_BYTES (OTA_MAX_BLOCKS / 8U)

enum ota_work_action {
	OTA_WORK_START,
	OTA_WORK_BLOCK,
	OTA_WORK_STATUS,
	OTA_WORK_APPLY,
	OTA_WORK_ABORT,
};

struct ota_pending {
	enum ota_work_action action;
	struct bt_conn *conn;
	uint32_t image_size;
	uint32_t image_crc;
	uint16_t block_id;
	uint16_t data_length;
	uint8_t data[OTA_BLOCK_WITH_CRC_MAX];
};

static void ota_work_handler(struct k_work *work);
static void ota_reset_work_handler(struct k_work *work);

static app_ota_notify_cb ota_notify;
static const struct flash_area *ota_area;
static uint32_t ota_area_size;
static atomic_t ota_work_busy = ATOMIC_INIT(0);
static struct ota_pending ota_pending;
static K_WORK_DEFINE(ota_work, ota_work_handler);
static K_WORK_DELAYABLE_DEFINE(ota_reset_work, ota_reset_work_handler);

static uint8_t ota_state;
static uint8_t ota_result;
static uint32_t ota_image_size;
static uint32_t ota_expected_crc;
static uint32_t ota_running_crc;
static uint16_t ota_total_blocks;
static uint16_t ota_received_blocks;
static uint8_t ota_bitmap[OTA_BITMAP_BYTES];

static uint16_t read_le16(const uint8_t *data)
{
	return (uint16_t)data[0] | ((uint16_t)data[1] << 8);
}

static uint32_t read_le32(const uint8_t *data)
{
	return (uint32_t)data[0] |
	       ((uint32_t)data[1] << 8) |
	       ((uint32_t)data[2] << 16) |
	       ((uint32_t)data[3] << 24);
}

static void write_le16(uint8_t *data, uint16_t value)
{
	data[0] = (uint8_t)value;
	data[1] = (uint8_t)(value >> 8);
}

static void write_le32(uint8_t *data, uint32_t value)
{
	data[0] = (uint8_t)value;
	data[1] = (uint8_t)(value >> 8);
	data[2] = (uint8_t)(value >> 16);
	data[3] = (uint8_t)(value >> 24);
}

static void ota_notify_status(struct bt_conn *conn, uint8_t state, uint8_t result)
{
	uint8_t response[11];

	if (ota_notify == NULL || conn == NULL) {
		return;
	}

	response[0] = APP_OTA_RSP_STATUS;
	response[1] = state;
	response[2] = result;
	write_le16(&response[3], ota_received_blocks);
	write_le16(&response[5], ota_total_blocks);
	write_le32(&response[7], ota_image_size);
	ota_notify(conn, response, sizeof(response));
}

static void ota_notify_ack(struct bt_conn *conn, uint16_t block_id,
			   uint8_t status)
{
	uint8_t response[4];

	if (ota_notify == NULL || conn == NULL) {
		return;
	}

	response[0] = APP_OTA_RSP_ACK;
	write_le16(&response[1], block_id);
	response[3] = status;
	ota_notify(conn, response, sizeof(response));
}

static void ota_reset_session(void)
{
	ota_state = OTA_STATE_IDLE;
	ota_result = OTA_RESULT_OK;
	ota_image_size = 0U;
	ota_expected_crc = 0U;
	ota_running_crc = 0U;
	ota_total_blocks = 0U;
	ota_received_blocks = 0U;
	memset(ota_bitmap, 0, sizeof(ota_bitmap));
}

static bool ota_bitmap_isset(uint16_t block_id)
{
	return (ota_bitmap[block_id / 8U] &
		(1U << (block_id % 8U))) != 0U;
}

static void ota_bitmap_set(uint16_t block_id)
{
	ota_bitmap[block_id / 8U] |= (uint8_t)(1U << (block_id % 8U));
	ota_received_blocks++;
}

static void ota_reset_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);
	sys_reboot(SYS_REBOOT_COLD);
}

static void ota_handle_start(struct ota_pending *pending)
{
	if ((pending->image_size == 0U) ||
	    ((pending->image_size % 4U) != 0U) ||
	    (pending->image_size > ota_area_size)) {
		ota_reset_session();
		ota_state = OTA_STATE_ERROR;
		ota_result = OTA_RESULT_BAD_LENGTH;
		LOG_ERR("OTA start rejected: size=%u area=%u",
			pending->image_size, ota_area_size);
		ota_notify_status(pending->conn, ota_state, ota_result);
		return;
	}

	ota_total_blocks = (uint16_t)((pending->image_size +
				       APP_OTA_BLOCK_PAYLOAD_MAX - 1U) /
				      APP_OTA_BLOCK_PAYLOAD_MAX);
	if (ota_total_blocks == 0U || ota_total_blocks > OTA_MAX_BLOCKS) {
		ota_reset_session();
		ota_state = OTA_STATE_ERROR;
		ota_result = OTA_RESULT_BAD_LENGTH;
		ota_notify_status(pending->conn, ota_state, ota_result);
		return;
	}

	ota_state = OTA_STATE_ERASING;
	ota_result = OTA_RESULT_OK;
	ota_notify_status(pending->conn, ota_state, ota_result);

	LOG_INF("OTA erase slot1: size=%u blocks=%u",
		pending->image_size, ota_total_blocks);

	if (flash_area_erase(ota_area, 0, ota_area_size) < 0) {
		ota_reset_session();
		ota_state = OTA_STATE_ERROR;
		ota_result = OTA_RESULT_FLASH_ERROR;
		LOG_ERR("OTA erase failed");
	} else {
		ota_image_size = pending->image_size;
		ota_expected_crc = pending->image_crc;
		ota_running_crc = 0U;
		ota_received_blocks = 0U;
		ota_state = OTA_STATE_RECEIVING;
	}

	ota_notify_status(pending->conn, ota_state, ota_result);
}

static void ota_handle_block(struct ota_pending *pending)
{
	const uint8_t *data = pending->data;
	const size_t crc_offset = pending->data_length;
	uint32_t offset;

	if (ota_state != OTA_STATE_RECEIVING ||
	    pending->block_id >= ota_total_blocks) {
		ota_notify_ack(pending->conn, pending->block_id,
			       OTA_ACK_BAD_STATE);
		return;
	}

	if (pending->data_length == 0U ||
	    pending->data_length > APP_OTA_BLOCK_PAYLOAD_MAX ||
	    epd_protocol_crc16(data, crc_offset) !=
		    read_le16(&data[crc_offset])) {
		ota_notify_ack(pending->conn, pending->block_id,
			       OTA_ACK_CRC_ERROR);
		return;
	}

	if (ota_bitmap_isset(pending->block_id)) {
		ota_notify_ack(pending->conn, pending->block_id,
			       OTA_ACK_DUPLICATE);
		return;
	}

	offset = (uint32_t)pending->block_id * APP_OTA_BLOCK_PAYLOAD_MAX;
	if ((offset + pending->data_length) > ota_image_size ||
	    flash_area_write(ota_area, offset, data, pending->data_length) < 0) {
		ota_state = OTA_STATE_ERROR;
		ota_result = OTA_RESULT_FLASH_ERROR;
		ota_notify_ack(pending->conn, pending->block_id,
			       OTA_ACK_FLASH_ERROR);
		return;
	}

	ota_running_crc = crc32_ieee_update(ota_running_crc, data,
					    pending->data_length);
	ota_bitmap_set(pending->block_id);
	ota_notify_ack(pending->conn, pending->block_id, OTA_ACK_OK);
}

static void ota_handle_apply(struct ota_pending *pending)
{
	int err;

	if (ota_state != OTA_STATE_RECEIVING ||
	    ota_received_blocks != ota_total_blocks) {
		ota_result = OTA_RESULT_BAD_STATE;
		ota_notify_status(pending->conn, ota_state, ota_result);
		return;
	}

	if (ota_running_crc != ota_expected_crc) {
		ota_state = OTA_STATE_ERROR;
		ota_result = OTA_RESULT_VERIFY_ERROR;
		LOG_ERR("OTA CRC mismatch: got=0x%08x expected=0x%08x",
			ota_running_crc, ota_expected_crc);
		ota_notify_status(pending->conn, ota_state, ota_result);
		return;
	}

	/* 校验 slot1 里的镜像头：必须是带 MCUboot header 的签名固件。
	 * 若误传未签名的 zephyr.bin（头部全 0），CRC 仍会通过，但 MCUboot
	 * 重启后会因镜像头无效而拒绝 swap，表现为「升级成功但版本不变」。
	 * 这里提前拦截并通过状态包回传，便于网页明确指出传错文件。 */
	{
		uint8_t header[4];
		int hdr_rc = flash_area_read(ota_area, 0, header, sizeof(header));

		if (hdr_rc < 0 || read_le32(header) != MCUBOOT_HEADER_MAGIC) {
			ota_state = OTA_STATE_ERROR;
			ota_result = OTA_RESULT_BAD_HEADER;
			LOG_ERR("OTA bad image header in slot1 (rc=%d): "
				"%02x %02x %02x %02x", hdr_rc,
				header[0], header[1], header[2], header[3]);
			ota_notify_status(pending->conn, ota_state, ota_result);
			return;
		}
	}

	err = boot_request_upgrade(1);
	if (err < 0) {
		ota_state = OTA_STATE_ERROR;
		ota_result = OTA_RESULT_FLASH_ERROR;
		LOG_ERR("boot_request_upgrade failed: %d", err);
		ota_notify_status(pending->conn, ota_state, ota_result);
		return;
	}

	ota_state = OTA_STATE_APPLYING;
	ota_result = OTA_RESULT_OK;
	LOG_INF("OTA image verified, rebooting for MCUboot swap");
	ota_notify_status(pending->conn, ota_state, ota_result);
	(void)k_work_schedule(&ota_reset_work, K_MSEC(300));
}

static void ota_work_handler(struct k_work *work)
{
	struct ota_pending pending;

	ARG_UNUSED(work);
	pending = ota_pending;

	switch (pending.action) {
	case OTA_WORK_START:
		ota_handle_start(&pending);
		break;
	case OTA_WORK_BLOCK:
		ota_handle_block(&pending);
		break;
	case OTA_WORK_STATUS:
		ota_notify_status(pending.conn, ota_state, ota_result);
		break;
	case OTA_WORK_APPLY:
		ota_handle_apply(&pending);
		break;
	case OTA_WORK_ABORT:
		ota_reset_session();
		ota_notify_status(pending.conn, ota_state, ota_result);
		break;
	default:
		break;
	}

	if (pending.conn != NULL) {
		bt_conn_unref(pending.conn);
	}
	atomic_clear(&ota_work_busy);
}

static int ota_queue(enum ota_work_action action, struct bt_conn *conn)
{
	if (!atomic_cas(&ota_work_busy, 0, 1)) {
		ota_notify_status(conn, ota_state, OTA_RESULT_BUSY);
		return -EBUSY;
	}

	memset(&ota_pending, 0, sizeof(ota_pending));
	ota_pending.action = action;
	ota_pending.conn = (conn != NULL) ? bt_conn_ref(conn) : NULL;
	return 0;
}

static void ota_submit(void)
{
	k_work_submit(&ota_work);
}

int app_ota_init(app_ota_notify_cb notify)
{
	int err;

	ota_notify = notify;
	ota_reset_session();

	err = flash_area_open(FIXED_PARTITION_ID(slot1_partition), &ota_area);
	if (err < 0) {
		LOG_ERR("OTA slot1 open failed: %d", err);
		return err;
	}
	ota_area_size = (uint32_t)ota_area->fa_size;
	LOG_INF("OTA ready: slot1=%u bytes", ota_area_size);
	return 0;
}

int app_ota_handle_rx(struct bt_conn *conn, const uint8_t *packet, size_t length)
{
	if (packet == NULL || length == 0U) {
		return -EINVAL;
	}

	switch (packet[0]) {
	case APP_OTA_CMD_START: {
		if (length != 10U) {
			ota_notify_status(conn, ota_state,
					  OTA_RESULT_BAD_LENGTH);
			return -EINVAL;
		}
		if (ota_queue(OTA_WORK_START, conn) < 0) {
			return 0;
		}
		ota_pending.image_size = read_le32(&packet[1]);
		ota_pending.image_crc = read_le32(&packet[5]);
		ota_submit();
		return 0;
	}

	case APP_OTA_CMD_BLOCK: {
		size_t data_with_crc;

		if (length < 7U ||
		    length > (7U + APP_OTA_BLOCK_PAYLOAD_MAX)) {
			ota_notify_status(conn, ota_state,
					  OTA_RESULT_BAD_LENGTH);
			return -EINVAL;
		}
		if (ota_queue(OTA_WORK_BLOCK, conn) < 0) {
			return 0;
		}
		ota_pending.block_id = read_le16(&packet[1]);
		ota_pending.data_length = (uint16_t)(length - 7U);
		data_with_crc = length - 5U;
		memcpy(ota_pending.data, &packet[5], data_with_crc);
		ota_submit();
		return 0;
	}

	case APP_OTA_CMD_STATUS:
	case APP_OTA_CMD_APPLY:
	case APP_OTA_CMD_ABORT: {
		int err;

		if (length != 1U) {
			return -EINVAL;
		}
		err = ota_queue((packet[0] == APP_OTA_CMD_STATUS) ?
					OTA_WORK_STATUS :
					((packet[0] == APP_OTA_CMD_APPLY) ?
						 OTA_WORK_APPLY :
						 OTA_WORK_ABORT),
				conn);
		if (err < 0) {
			return err;
		}
		ota_submit();
		return 0;
	}

	default:
		return -ENOTSUP;
	}
}

void app_ota_on_disconnect(void)
{
	if (!atomic_get(&ota_work_busy)) {
		ota_reset_session();
	}
}
