/* SPDX-License-Identifier: Apache-2.0 */

#ifndef OTA_APP_OTA_H_
#define OTA_APP_OTA_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct bt_conn;

typedef void (*app_ota_notify_cb)(struct bt_conn *conn,
				  const uint8_t *data, size_t length);

/* BLE OTA commands (sent on the existing EPD RX characteristic):
 *   0x40 OTA_START  : [cmd][size:4 LE][crc32:4 LE][flags:1]
 *   0x41 OTA_BLOCK   : [cmd][id:2 LE][len:2 LE][payload][crc16:2 LE]
 *   0x42 OTA_STATUS  : [cmd]
 *   0x43 OTA_APPLY   : [cmd]
 *   0x44 OTA_ABORT   : [cmd]
 *
 * Notifications on RX/TX:
 *   0xB0 status: [state][result][received:2 LE][total:2 LE][image_size:4 LE]
 *   0xB1 block ack: [block_id:2 LE][status]
 */
#define APP_OTA_CMD_START 0x40U
#define APP_OTA_CMD_BLOCK 0x41U
#define APP_OTA_CMD_STATUS 0x42U
#define APP_OTA_CMD_APPLY 0x43U
#define APP_OTA_CMD_ABORT 0x44U

#define APP_OTA_RSP_STATUS 0xB0U
#define APP_OTA_RSP_ACK 0xB1U

#define APP_OTA_BLOCK_PAYLOAD_MAX 236U

int app_ota_init(app_ota_notify_cb notify);
int app_ota_handle_rx(struct bt_conn *conn, const uint8_t *packet, size_t length);
void app_ota_on_disconnect(void);

#endif /* OTA_APP_OTA_H_ */
