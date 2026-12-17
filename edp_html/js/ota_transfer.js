/**
 * BLE OTA transfer for the nRF52832 EPD firmware.
 *
 * Commands are sent on the existing EPD RX characteristic. Replies arrive as
 * 0xB0/0xB1 notifications on the same characteristic (and the TX mirror).
 */

const OtaTransfer = (() => {
    const CMD = {
        START: 0x40,
        BLOCK: 0x41,
        STATUS: 0x42,
        APPLY: 0x43,
        ABORT: 0x44
    };
    const RSP = {
        STATUS: 0xb0,
        ACK: 0xb1
    };
    const STATE = {
        IDLE: 0,
        ERASING: 1,
        RECEIVING: 2,
        APPLYING: 3,
        ERROR: 4
    };
    const BLOCK_SIZE = 236;
    const MAX_IMAGE_SIZE = 240 * 1024;
    const BLOCK_TIMEOUT_MS = 6000;
    const STATUS_TIMEOUT_MS = 30000;

    let characteristic = null;
    let log = () => {};
    let busy = false;
    let lastAck = null;
    let lastStatus = null;
    let pendingAck = null;
    let pendingStatus = null;

    function setCharacteristics(char) {
        characteristic = char;
    }

    function setLogCallback(cb) {
        if (typeof cb === 'function') log = cb;
    }

    function isBusy() {
        return busy;
    }

    function reset() {
        lastAck = null;
        lastStatus = null;
        if (pendingAck) {
            clearTimeout(pendingAck.timer);
            pendingAck.reject(new Error('BLE disconnected'));
            pendingAck = null;
        }
        if (pendingStatus) {
            clearTimeout(pendingStatus.timer);
            pendingStatus.reject(new Error('BLE disconnected'));
            pendingStatus = null;
        }
    }

    function crc16(data) {
        let crc = 0xffff;
        for (let i = 0; i < data.length; i++) {
            crc ^= data[i];
            for (let j = 0; j < 8; j++) {
                crc = (crc >> 1) ^ ((crc & 1) ? 0x8408 : 0);
            }
        }
        return crc & 0xffff;
    }

    function crc32(data) {
        let crc = 0xffffffff;
        for (let i = 0; i < data.length; i++) {
            crc ^= data[i];
            for (let j = 0; j < 8; j++) {
                crc = ((crc >>> 1) ^ (0xedb88320 & -(crc & 1))) >>> 0;
            }
        }
        return (crc ^ 0xffffffff) >>> 0;
    }

    function putLe16(bytes, offset, value) {
        bytes[offset] = value & 0xff;
        bytes[offset + 1] = (value >> 8) & 0xff;
    }

    function putLe32(bytes, offset, value) {
        bytes[offset] = value & 0xff;
        bytes[offset + 1] = (value >> 8) & 0xff;
        bytes[offset + 2] = (value >> 16) & 0xff;
        bytes[offset + 3] = (value >> 24) & 0xff;
    }

    function u16(data, offset) {
        return data[offset] | (data[offset + 1] << 8);
    }

    function u32(data, offset) {
        return (data[offset] |
            (data[offset + 1] << 8) |
            (data[offset + 2] << 16) |
            (data[offset + 3] << 24)) >>> 0;
    }

    function sleep(ms) {
        return new Promise(resolve => setTimeout(resolve, ms));
    }

    async function requestMtu() {
        try {
            const gatt = characteristic && characteristic.service &&
                characteristic.service.device && characteristic.service.device.gatt;
            if (gatt && typeof gatt.requestMTU === 'function') {
                await gatt.requestMTU(247);
                await sleep(200);
                log('[OTA] 已请求 MTU=247');
            }
        } catch (e) {
            log('[OTA] MTU 请求失败，继续使用当前 MTU: ' + e.message);
        }
    }

    async function writePacket(packet) {
        if (!characteristic) throw new Error('BLE 未连接');
        await characteristic.writeValueWithResponse(packet);
    }

    function settlePending(pending, data) {
        if (!pending) return false;
        clearTimeout(pending.timer);
        if (pending === pendingStatus) pendingStatus = null;
        if (pending === pendingAck) pendingAck = null;
        pending.resolve(data);
        return true;
    }

    function handleNotification(data) {
        if (!data || data.length === 0) return false;

        if (data[0] === RSP.STATUS) {
            lastStatus = data;
            if (pendingStatus && pendingStatus.predicate(data)) {
                settlePending(pendingStatus, data);
            }
            return true;
        }

        if (data[0] === RSP.ACK) {
            lastAck = data;
            if (pendingAck && u16(data, 1) === pendingAck.blockId) {
                settlePending(pendingAck, data);
            }
            return true;
        }

        return false;
    }

    function waitForStatus(predicate, timeoutMs) {
        if (lastStatus && predicate(lastStatus)) {
            return Promise.resolve(lastStatus);
        }
        return new Promise((resolve, reject) => {
            if (pendingStatus) {
                clearTimeout(pendingStatus.timer);
                pendingStatus.reject(new Error('新的 OTA 状态等待取消了上一次等待'));
            }
            const pending = {
                predicate,
                resolve,
                reject,
                timer: null
            };
            pending.timer = setTimeout(() => {
                if (pendingStatus === pending) pendingStatus = null;
                reject(new Error('等待设备状态超时'));
            }, timeoutMs);
            pendingStatus = pending;
        });
    }

    function waitForAck(blockId, timeoutMs) {
        if (lastAck && u16(lastAck, 1) === blockId) {
            return Promise.resolve(lastAck);
        }
        return new Promise((resolve, reject) => {
            if (pendingAck) {
                clearTimeout(pendingAck.timer);
                pendingAck.reject(new Error('新的 OTA 块等待取消了上一次等待'));
            }
            const pending = {
                blockId,
                resolve,
                reject,
                timer: null
            };
            pending.timer = setTimeout(() => {
                if (pendingAck === pending) pendingAck = null;
                reject(new Error('等待块 ' + blockId + ' 确认超时'));
            }, timeoutMs);
            pendingAck = pending;
        });
    }

    async function flash(file, progressCallback) {
        if (!characteristic) throw new Error('请先连接设备');
        if (busy) throw new Error('已有 OTA 任务正在进行');
        if (!file) throw new Error('请选择固件文件');

        busy = true;
        reset();
        try {
            await requestMtu();

            const original = new Uint8Array(await file.arrayBuffer());
            if (original.length === 0) throw new Error('固件文件为空');
            if (original.length > MAX_IMAGE_SIZE) {
                throw new Error('固件超过 240 KiB，无法写入升级槽');
            }

            const paddedLength = Math.ceil(original.length / 4) * 4;
            const image = new Uint8Array(paddedLength);
            image.set(original);
            const imageCrc = crc32(image);
            const totalBlocks = Math.ceil(image.length / BLOCK_SIZE);

            log(`[OTA] 文件=${file.name} 原始=${original.length} 字节 ` +
                `补齐=${image.length} 字节 CRC32=0x${imageCrc.toString(16)} ` +
                `块数=${totalBlocks}`);

            lastStatus = null;
            const start = new Uint8Array(10);
            start[0] = CMD.START;
            putLe32(start, 1, image.length);
            putLe32(start, 5, imageCrc);
            start[9] = 0;
            await writePacket(start);

            const started = await waitForStatus(status =>
                status[1] === STATE.RECEIVING || status[1] === STATE.ERROR,
                STATUS_TIMEOUT_MS);
            if (started[1] === STATE.ERROR) {
                throw new Error('设备拒绝 OTA 启动，result=' + started[2]);
            }

            for (let blockId = 0; blockId < totalBlocks; blockId++) {
                const offset = blockId * BLOCK_SIZE;
                const payloadLength = Math.min(BLOCK_SIZE, image.length - offset);
                // Packet: [cmd][id:2][len:2][payload][crc16:2]
                // Total = 5 + payloadLength + 2 = 7 + payloadLength.
                // Do NOT add extra bytes: 236-byte payload -> 243 bytes,
                // which fits the ATT MTU-3 limit (247-3=244). Oversized
                // writes force Chrome into prepare-write (long write),
                // rejected by the device (CONFIG_BT_ATT_PREPARE_COUNT=0)
                // with ATT 0x06 "Request Not Supported".
                const packet = new Uint8Array(7 + payloadLength);
                packet[0] = CMD.BLOCK;
                putLe16(packet, 1, blockId);
                putLe16(packet, 3, payloadLength);
                packet.set(image.subarray(offset, offset + payloadLength), 5);
                putLe16(packet, 5 + payloadLength,
                    crc16(packet.subarray(5, 5 + payloadLength)));

                lastAck = null;
                await writePacket(packet);
                const ack = await waitForAck(blockId, BLOCK_TIMEOUT_MS);
                if (ack[3] !== 0x01) {
                    throw new Error('块 ' + blockId + ' 写入失败，ack=' + ack[3]);
                }

                if (typeof progressCallback === 'function') {
                    progressCallback(blockId + 1, totalBlocks);
                }
            }

            lastStatus = null;
            await writePacket(new Uint8Array([CMD.STATUS]));
            const status = await waitForStatus(s => s[0] === RSP.STATUS,
                STATUS_TIMEOUT_MS);
            if (u16(status, 5) !== totalBlocks || u16(status, 3) !== totalBlocks) {
                throw new Error(`设备块计数不一致: ${u16(status, 3)}/${u16(status, 5)}`);
            }

            log('[OTA] 所有块已确认，请求应用新固件');
            lastStatus = null;
            await writePacket(new Uint8Array([CMD.APPLY]));
            try {
                const applied = await waitForStatus(s =>
                    s[1] === STATE.APPLYING || s[1] === STATE.ERROR, 5000);
                if (applied[1] === STATE.ERROR) {
                    const rc = applied[2];
                    const rcText = {
                        1: '长度错误', 2: '状态错误', 3: 'CRC错误',
                        4: 'Flash写入错误', 5: '忙', 6: '校验失败',
                        7: '镜像头无效（传错文件！应用 zephyr.signed.bin，不是 zephyr.bin/.hex）'
                    }[rc] || ('未知 result=' + rc);
                    throw new Error('设备拒绝升级: ' + rcText + ' (result=' + rc + ')');
                }
            } catch (e) {
                if (e.message.includes('超时')) {
                    log('[OTA] 设备已开始重启，未收到最终状态通知');
                } else {
                    throw e;
                }
            }

            log('[OTA] 固件升级完成，设备正在重启');
        } finally {
            busy = false;
        }
    }

    return {
        CMD,
        RSP,
        STATE,
        setCharacteristics,
        setLogCallback,
        handleNotification,
        isBusy,
        reset,
        flash
    };
})();
