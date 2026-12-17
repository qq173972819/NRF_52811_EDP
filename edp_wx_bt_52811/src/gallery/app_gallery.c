/* SPDX-License-Identifier: Apache-2.0 */

#include "app_gallery.h"

#include <errno.h>
#include <string.h>

#include <zephyr/drivers/flash.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/storage/flash_map.h>
#include <zephyr/sys/crc.h>

#include "epd/epd_154d.h"
#include "led/app_led.h"
#include "protocol/epd_protocol.h"

LOG_MODULE_REGISTER(app_gallery, CONFIG_LOG_DEFAULT_LEVEL);

#define GALLERY_AREA_ID FIXED_PARTITION_ID(storage_partition)

#define META_PAGE_SIZE   4096U
#define META_PAGE_A_OFF  0U
#define META_PAGE_B_OFF  META_PAGE_SIZE
#define IMAGE_BASE_OFF   (2U * META_PAGE_SIZE)
#define META_MAGIC       0x47414C31U /* "GAL1" */
#define META_VERSION     1U
#define META_SIZE        32U

/* meta 结构（32 B，LE）：
 *  0 magic:4  4 version:1  5 mode:1  6 count:1  7 current:1
 *  8 interval:1  9 valid_mask:1  10..11 reserved  12 seq:4
 *  16..19 crc32(0..15)  20..31 reserved
 */
struct gallery_meta {
	uint32_t magic;
	uint8_t version;
	uint8_t mode;
	uint8_t count;
	uint8_t current;
	uint8_t interval;
	uint8_t valid_mask;
	uint8_t reserved0[2];
	uint32_t seq;
	uint32_t crc;
	uint8_t reserved1[12];
};

BUILD_ASSERT(sizeof(struct gallery_meta) == META_SIZE);

static const struct flash_area *gallery_area;
static struct gallery_meta meta;
static uint8_t meta_page;          /* 当前生效的元数据页：0=A 1=B */
static uint32_t meta_seq;
static app_gallery_notify_cb notify_cb;
static app_gallery_changed_cb changed_cb;

/* 最近一次刷图诊断，通过 0xB2 状态包的两个保留字节回传上位机：
 * resp[6] = 刷过的图槽号（0xFF 表示尚未刷过）
 * resp[7] = 错误码绝对值（0 = 成功）
 */
#define GALLERY_NO_SHOW 0xFFU
static uint8_t last_show_index = GALLERY_NO_SHOW;
static uint8_t last_show_error;
static void gallery_record_show(uint8_t index, int rc)
{
	last_show_index = index;
	last_show_error = (rc < 0) ? (uint8_t)-rc : 0U;
	if (rc == 0) {
		app_led_refresh_flash();
	}
}

/* 图库配置/图片发生变化，通知电源层重排轮播定时器 */
static void gallery_config_changed(void)
{
	if (changed_cb != NULL) {
		changed_cb();
	}
}

/* 写图槽状态机（分块写入，非阻塞 BLE 回调） */
static uint8_t wr_index;
static bool wr_active;

static uint32_t meta_crc(const struct gallery_meta *m)
{
	return crc32_ieee((const uint8_t *)m, offsetof(struct gallery_meta, crc));
}

static int meta_load_page(uint8_t page, struct gallery_meta *out)
{
	const uint32_t off = (page == 0U) ? META_PAGE_A_OFF : META_PAGE_B_OFF;
	int rc;

	rc = flash_area_read(gallery_area, off, out, META_SIZE);
	if (rc < 0) {
		return rc;
	}
	if (out->magic != META_MAGIC || out->version != META_VERSION) {
		return -EINVAL;
	}
	if (out->crc != meta_crc(out)) {
		return -EIO;
	}
	return 0;
}

static void meta_normalize(void)
{
	if (meta.mode > APP_GALLERY_MODE_CAROUSEL) {
		meta.mode = APP_GALLERY_MODE_SINGLE;
	}
	if (meta.count > APP_GALLERY_MAX_IMAGES) {
		meta.count = 0U;
	}
	meta.valid_mask &= (uint8_t)((1U << APP_GALLERY_MAX_IMAGES) - 1U);
	if (meta.interval == 0U) {
		meta.interval = 10U;
	}
	if (meta.current >= APP_GALLERY_MAX_IMAGES ||
	    (meta.valid_mask & (1U << meta.current)) == 0U) {
		/* 定位第一张有效图 */
		uint8_t i;

		meta.current = APP_GALLERY_MAX_IMAGES;
		for (i = 0U; i < APP_GALLERY_MAX_IMAGES; i++) {
			if ((meta.valid_mask & (1U << i)) != 0U) {
				meta.current = i;
				break;
			}
		}
	}
}

static int meta_save(void)
{
	const uint8_t new_page = (meta_page == 0U) ? 1U : 0U;
	const uint32_t off = (new_page == 0U) ? META_PAGE_A_OFF : META_PAGE_B_OFF;
	int rc;

	meta.magic = META_MAGIC;
	meta.version = META_VERSION;
	meta.seq = ++meta_seq;
	meta.crc = meta_crc(&meta);

	rc = flash_area_erase(gallery_area, off, META_PAGE_SIZE);
	if (rc < 0) {
		LOG_ERR("meta erase page %u failed: %d", new_page, rc);
		return rc;
	}
	rc = flash_area_write(gallery_area, off, &meta, META_SIZE);
	if (rc < 0) {
		LOG_ERR("meta write page %u failed: %d", new_page, rc);
		return rc;
	}

	struct gallery_meta verify;

	rc = meta_load_page(new_page, &verify);
	if (rc < 0 || verify.seq != meta.seq) {
		LOG_ERR("meta verify failed: %d", rc);
		return -EIO;
	}
	meta_page = new_page;
	return 0;
}

int app_gallery_init(void)
{
	struct gallery_meta a;
	struct gallery_meta b;
	int rc;
	int rc_a;
	int rc_b;

	if (gallery_area != NULL) {
		return 0;
	}

	rc = flash_area_open(GALLERY_AREA_ID, &gallery_area);
	if (rc < 0) {
		LOG_ERR("gallery flash area open failed: %d", rc);
		return rc;
	}

	memset(&meta, 0, sizeof(meta));
	meta.mode = APP_GALLERY_MODE_SINGLE;
	meta.interval = 10U;
	meta.current = APP_GALLERY_MAX_IMAGES;
	meta_page = 0U;
	meta_seq = 0U;

	rc_a = meta_load_page(0U, &a);
	rc_b = meta_load_page(1U, &b);
	if (rc_a == 0 && rc_b == 0) {
		if (b.seq >= a.seq) {
			meta = b;
			meta_page = 1U;
		} else {
			meta = a;
			meta_page = 0U;
		}
		meta_seq = meta.seq;
	} else if (rc_a == 0) {
		meta = a;
		meta_page = 0U;
		meta_seq = meta.seq;
	} else if (rc_b == 0) {
		meta = b;
		meta_page = 1U;
		meta_seq = meta.seq;
	} else {
		/* 无有效元数据：擦除元数据两页，建立初始副本 */
		(void)flash_area_erase(gallery_area, META_PAGE_A_OFF, META_PAGE_SIZE);
		(void)flash_area_erase(gallery_area, META_PAGE_B_OFF, META_PAGE_SIZE);
		(void)meta_save();
	}

	meta_normalize();
	LOG_INF("gallery: mode=%u count=%u current=%u interval=%u mask=0x%02x",
		meta.mode, meta.count, meta.current, meta.interval, meta.valid_mask);
	return 0;
}

int app_gallery_get_info(struct app_gallery_info *info)
{
	if (info == NULL) {
		return -EINVAL;
	}
	info->mode = meta.mode;
	info->count = meta.count;
	info->current = meta.current;
	info->interval_min = meta.interval;
	info->valid_mask = meta.valid_mask;
	return 0;
}

bool app_gallery_is_valid(uint8_t index)
{
	return index < APP_GALLERY_MAX_IMAGES &&
	       (meta.valid_mask & (1U << index)) != 0U;
}

static void notify_status(void)
{
	uint8_t resp[8];

	if (notify_cb == NULL) {
		return;
	}
	resp[0] = APP_GALLERY_RSP_STATUS;
	resp[1] = meta.mode;
	resp[2] = meta.count;
	resp[3] = meta.current;
	resp[4] = meta.interval;
	resp[5] = meta.valid_mask;
	resp[6] = last_show_index;
	resp[7] = last_show_error;
	notify_cb(resp, sizeof(resp));
}

void app_gallery_set_notify(app_gallery_notify_cb cb)
{
	notify_cb = cb;
}

void app_gallery_set_changed_cb(app_gallery_changed_cb cb)
{
	changed_cb = cb;
}

int app_gallery_set_mode(uint8_t mode)
{
	if (mode > APP_GALLERY_MODE_CAROUSEL) {
		return -EINVAL;
	}
	meta.mode = mode;
	LOG_INF("gallery: mode=%s", mode == APP_GALLERY_MODE_CAROUSEL ?
		"carousel" : "single");
	return meta_save();
}

int app_gallery_set_interval(uint8_t minutes)
{
	if (minutes == 0U) {
		return -EINVAL;
	}
	meta.interval = minutes;
	LOG_INF("gallery: interval=%u min", minutes);
	return meta_save();
}

int app_gallery_set_current(uint8_t index)
{
	if (!app_gallery_is_valid(index)) {
		return -EINVAL;
	}
	meta.current = index;
	return meta_save();
}

static uint32_t image_offset(uint8_t index)
{
	return IMAGE_BASE_OFF + (uint32_t)index * APP_GALLERY_SLOT_BYTES;
}

static int gallery_erase_slot(uint8_t index)
{
	uint32_t off = image_offset(index);
	uint8_t page;

	for (page = 0U; page < 3U; page++) {
		int rc = flash_area_erase(gallery_area,
					  off + (uint32_t)page * META_PAGE_SIZE,
					  META_PAGE_SIZE);
		if (rc < 0) {
			return rc;
		}
	}
	return 0;
}

static int gallery_write_chunk(uint8_t index, uint16_t off,
			       const uint8_t *data, size_t length)
{
	if (!wr_active || index != wr_index ||
	    (uint32_t)off + length > APP_GALLERY_IMAGE_BYTES) {
		return -EINVAL;
	}
	return flash_area_write(gallery_area, image_offset(index) + off,
				data, length);
}

static int gallery_commit(uint8_t index)
{
	if (index >= APP_GALLERY_MAX_IMAGES) {
		return -EINVAL;
	}
	wr_active = false;
	meta.valid_mask |= (1U << index);
	if (meta.count <= index) {
		meta.count = index + 1U;
	}
	meta.current = index;
	LOG_INF("gallery: image %u committed (count=%u)", index, meta.count);
	return meta_save();
}

int app_gallery_show_image(uint8_t index)
{
	static uint8_t buf[512];
	uint32_t off;
	size_t remaining = APP_GALLERY_IMAGE_BYTES;
	int rc;

	if (!app_gallery_is_valid(index)) {
		return -EINVAL;
	}

	rc = epd_154d_init();
	if (rc < 0) {
		return rc;
	}
	rc = epd_154d_begin_image();
	if (rc < 0) {
		return rc;
	}

	off = image_offset(index);
	while (remaining > 0U) {
		const size_t chunk = MIN(sizeof(buf), remaining);

		rc = flash_area_read(gallery_area, off, buf, chunk);
		if (rc < 0) {
			LOG_ERR("gallery read failed: %d", rc);
			return rc;
		}
		rc = epd_154d_write_image(buf, chunk);
		if (rc < 0) {
			return rc;
		}
		off += chunk;
		remaining -= chunk;
	}

	rc = epd_154d_refresh();
	(void)epd_154d_abort();
	LOG_INF("gallery: displayed image %u", index);
	return rc;
}

int app_gallery_show_next(void)
{
	uint8_t i;
	uint8_t next = meta.current;

	for (i = 1U; i <= APP_GALLERY_MAX_IMAGES; i++) {
		uint8_t candidate = (uint8_t)((meta.current + i) %
					      APP_GALLERY_MAX_IMAGES);

		if (app_gallery_is_valid(candidate)) {
			next = candidate;
			break;
		}
	}

	meta.current = next;
	int rc = meta_save();
	if (rc < 0) {
		LOG_ERR("gallery: save current failed: %d", rc);
		return rc;
	}
	rc = app_gallery_show_image(next);
	gallery_record_show(next, rc);
	if (rc < 0) {
		return rc;
	}
	return (int)next;
}

static uint16_t read_le16(const uint8_t *data)
{
	return (uint16_t)data[0] | ((uint16_t)data[1] << 8);
}

bool app_gallery_handle_rx(const uint8_t *packet, size_t length)
{
	if (packet == NULL || length == 0U || packet[0] < 0x50U ||
	    packet[0] > 0x57U) {
		return false;
	}

	switch (packet[0]) {
	case APP_GALLERY_CMD_QUERY:
		notify_status();
		break;

	case APP_GALLERY_CMD_SET_MODE:
		if (length < 2U || app_gallery_set_mode(packet[1]) < 0) {
			LOG_WRN("gallery: bad set mode");
		} else {
			gallery_config_changed();
		}
		notify_status();
		break;

	case APP_GALLERY_CMD_SET_INTERVAL:
		if (length < 2U || app_gallery_set_interval(packet[1]) < 0) {
			LOG_WRN("gallery: bad set interval");
		} else {
			gallery_config_changed();
		}
		notify_status();
		break;

	case APP_GALLERY_CMD_SET_CURRENT:
		if (length < 2U || app_gallery_set_current(packet[1]) < 0) {
			LOG_WRN("gallery: bad set current");
		} else {
			/* 跳转后立即把该图刷到屏幕上 */
			int rc = app_gallery_show_image(packet[1]);

			gallery_record_show(packet[1], rc);
			if (rc < 0) {
				LOG_ERR("gallery: jump show image %u failed: %d",
					packet[1], rc);
			}
			gallery_config_changed();
		}
		notify_status();
		break;

	case APP_GALLERY_CMD_WRITE_BEGIN: {
		uint8_t index = (length >= 2U) ? packet[1] : 0U;

		if (index >= APP_GALLERY_MAX_IMAGES ||
		    gallery_erase_slot(index) < 0) {
			LOG_WRN("gallery: begin failed index=%u", index);
			break;
		}
		wr_index = index;
		wr_active = true;
		LOG_INF("gallery: begin write image %u", index);
		break;
	}

	case APP_GALLERY_CMD_WRITE_BLOCK: {
		/* [0x55][index:1][off:2][crc16:2][data...] */
		uint8_t index;
		uint16_t off;
		uint16_t crc_expected;
		const uint8_t *data;
		size_t data_len;

		if (length < 7U) {
			break;
		}
		index = packet[1];
		off = read_le16(&packet[2]);
		crc_expected = read_le16(&packet[4]);
		data = &packet[6];
		data_len = length - 6U;
		if (epd_protocol_crc16(data, data_len) != crc_expected) {
			LOG_WRN("gallery: block crc mismatch idx=%u off=%u",
				index, off);
			break;
		}
		(void)gallery_write_chunk(index, off, data, data_len);
		break;
	}

	case APP_GALLERY_CMD_WRITE_END: {
		uint8_t index = (length >= 2U) ? packet[1] : 0U;

		/* 图库按整组上传：每写完一张只保存元数据、重排轮播计时，
		 * 不刷屏；整组传完后由上位机发 SET_CURRENT(0) 刷第 1 张。
		 * 跳转（SET_CURRENT）仍会立即刷对应图。 */
		if (gallery_commit(index) < 0) {
			LOG_WRN("gallery: commit failed");
		} else {
			gallery_config_changed();
		}
		notify_status();
		break;
	}

	case APP_GALLERY_CMD_ERASE_ALL: {
		uint8_t i;

		for (i = 0U; i < APP_GALLERY_MAX_IMAGES; i++) {
			(void)gallery_erase_slot(i);
		}
		meta.count = 0U;
		meta.valid_mask = 0U;
		meta.current = APP_GALLERY_MAX_IMAGES;
		wr_active = false;
		(void)meta_save();
		LOG_INF("gallery: erased all");
		gallery_config_changed();
		notify_status();
		break;
	}

	default:
		break;
	}

	return true;
}
