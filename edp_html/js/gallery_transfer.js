/*
 * gallery_transfer.js — 1.54 多图图库协议（固件 0x50..0x57）
 *
 * 图库命令（写 RX 特征）：
 *   0x50 QUERY                     查询图库状态 -> 收到 0xB2 notify
 *   0x51 SET_MODE   [mode]         0=单图 1=轮播
 *   0x52 SET_INTERVAL [min]        轮播间隔（分钟 1..255）
 *   0x53 SET_CURRENT [idx]         设置当前播放位置
 *   0x54 WRITE_BEGIN [idx]         开始写图槽（擦除 3 页）
 *   0x55 WRITE_BLOCK [idx][off:2][crc16:2][data...]  分块写，crc 覆盖 data
 *   0x56 WRITE_END [idx]           提交图槽
 *   0x57 ERASE_ALL                 清空图库
 *
 * 状态响应 0xB2: [0xB2][mode][count][current][interval][valid_mask][last_show][show_err]
 *   last_show = 最近刷过的图槽号，0xFF 表示尚未刷过
 *   show_err  = 刷图错误码绝对值，0 表示成功
 */

const GalleryCmd = {
    QUERY: 0x50,
    SET_MODE: 0x51,
    SET_INTERVAL: 0x52,
    SET_CURRENT: 0x53,
    WRITE_BEGIN: 0x54,
    WRITE_BLOCK: 0x55,
    WRITE_END: 0x56,
    ERASE_ALL: 0x57,
};

const GalleryRsp = {
    STATUS: 0xB2,
};

const GalleryMode = {
    SINGLE: 0,
    CAROUSEL: 1,
};

const GalleryTransfer = {
    characteristic: null,
    logCb: null,
    onStatus: null,
    chunkSize: 200,   // 每块 data 字节数，含头 6B 后约 206B < ATT 244
    lastInfo: null,

    setCharacteristics(characteristic) {
        this.characteristic = characteristic;
    },

    setLogCallback(cb) {
        this.logCb = cb;
    },

    setStatusCallback(cb) {
        this.onStatus = cb;
    },

    log(msg) {
        if (this.logCb) this.logCb(msg);
        else console.log('[Gallery] ' + msg);
    },

    crc16(data) {
        let crc = 0xFFFF;
        for (let i = 0; i < data.length; i++) {
            crc ^= data[i];
            for (let j = 0; j < 8; j++) {
                crc = (crc & 1) ? (crc >>> 1) ^ 0x8408 : crc >>> 1;
            }
        }
        return crc & 0xFFFF;
    },

    async writeRaw(bytes, withResponse = true) {
        if (!this.characteristic) throw new Error('未连接到设备');
        const data = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
        if (withResponse) {
            await this.characteristic.writeValueWithResponse(data);
        } else {
            await this.characteristic.writeValueWithoutResponse(data);
        }
    },

    /* 解析并保存 0xB2 状态通知；由 main.js 的 handleNotify 调用 */
    handleNotification(value) {
        const data = new Uint8Array(value.buffer, value.byteOffset, value.byteLength);
        if (data.length < 6 || data[0] !== GalleryRsp.STATUS) return false;
        const info = {
            mode: data[1],
            count: data[2],
            current: data[3],
            interval: data[4],
            validMask: data[5],
            lastShow: data.length > 6 ? data[6] : 0xFF,
            showError: data.length > 7 ? data[7] : 0,
        };
        this.lastInfo = info;
        let showText = '尚未刷过';
        if (info.lastShow !== 0xFF) {
            showText = `槽${info.lastShow} ${info.showError === 0 ? '成功' :
                '失败(err=' + info.showError + ')'}`;
        }
        this.log(`[图库] 状态: 模式=${info.mode === GalleryMode.CAROUSEL ? '轮播' : '单图'}, ` +
                 `图片数=${info.count}, 当前=${info.current}, 间隔=${info.interval}分, ` +
                 `有效掩码=0x${info.validMask.toString(16)}, 刷图=${showText}`);
        if (this.onStatus) this.onStatus(info);
        return true;
    },

    async query() {
        await this.writeRaw([GalleryCmd.QUERY]);
    },

    async setMode(mode) {
        if (mode !== GalleryMode.SINGLE && mode !== GalleryMode.CAROUSEL) {
            throw new Error('无效模式');
        }
        await this.writeRaw([GalleryCmd.SET_MODE, mode]);
        this.log(`[图库] 设置模式: ${mode === GalleryMode.CAROUSEL ? '轮播' : '单图'}`);
    },

    async setInterval(minutes) {
        const m = Math.max(1, Math.min(255, Math.floor(minutes)));
        await this.writeRaw([GalleryCmd.SET_INTERVAL, m]);
        this.log(`[图库] 设置轮播间隔: ${m} 分钟`);
    },

    async setCurrent(index) {
        await this.writeRaw([GalleryCmd.SET_CURRENT, index]);
        this.log(`[图库] 设置当前图: ${index}`);
    },

    async eraseAll() {
        await this.writeRaw([GalleryCmd.ERASE_ALL]);
        this.log('[图库] 已清空');
    },

    /**
     * 上传一张图到图槽 index。
     * @param {number} index 图槽 0..4
     * @param {Uint8Array} data 10000 字节 2bpp 数据
     * @param {function} onProgress (sent, total) 进度回调
     */
    async uploadImage(index, data, onProgress = null) {
        if (index < 0 || index > 4) throw new Error('图槽索引必须是 0..4');
        if (!(data instanceof Uint8Array)) data = new Uint8Array(data);
        if (data.length !== 10000) {
            throw new Error(`图片数据必须为 10000 字节，实际 ${data.length}`);
        }

        this.log(`[图库] 开始写图槽 ${index} (${data.length} 字节)`);
        await this.writeRaw([GalleryCmd.WRITE_BEGIN, index]);

        const chunk = this.chunkSize;
        const total = Math.ceil(data.length / chunk);
        let sent = 0;

        for (let off = 0; off < data.length; off += chunk) {
            const slice = data.subarray(off, Math.min(off + chunk, data.length));
            const crc = this.crc16(slice);
            const packet = new Uint8Array(6 + slice.length);
            packet[0] = GalleryCmd.WRITE_BLOCK;
            packet[1] = index;
            packet[2] = off & 0xFF;
            packet[3] = (off >> 8) & 0xFF;
            packet[4] = crc & 0xFF;
            packet[5] = (crc >> 8) & 0xFF;
            packet.set(slice, 6);
            await this.writeRaw(packet);

            sent++;
            if (onProgress) onProgress(sent, total);
        }

        await this.writeRaw([GalleryCmd.WRITE_END, index]);
        this.log(`[图库] 图槽 ${index} 写入完成`);
    },
};

if (typeof window !== 'undefined') {
    window.GalleryTransfer = GalleryTransfer;
    window.GalleryCmd = GalleryCmd;
    window.GalleryMode = GalleryMode;
}
