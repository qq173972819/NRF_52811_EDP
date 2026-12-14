# NRF_52811_EDP

nRF52811 / nRF52832 + Web Bluetooth 的墨水屏显示方案。设备端跑 Zephyr RTOS，通过 BLE GATT 接收图片数据刷到 1.54 寸四色墨水屏；网页端为纯前端 Web BLE 上位机，无需安装 App，Chrome/Edge 打开即用。nRF52832 目标额外支持 BLE OTA；nRF52811 因 Flash 容量限制保持无 Bootloader 的直接运行方式。

```
浏览器(Web BLE) ──BLE GATT──> nRF52811 / nRF52832 ──SPI──> GDEM0154F51H 1.54" 四色屏
                                      ├──> 状态 LED(P0.11)
                                      └──> [仅 52832] MCUboot + OTA 升级槽
```

## 目录结构

| 路径 | 说明 |
|---|---|
| `edp_wx_bt_52811/` | 1.54 寸（200×200）Zephyr 固件源码（含 nRF52811 / nRF52832 自定义 board） |
| `edp_wx_bt_52811/sysbuild/sysbuild_52832.conf` | 仅 52832 构建使用的 MCUboot sysbuild 配置 |
| `edp_wx_bt_52811_A0/` | 华为 A0 屏（768×552）固件工程，独立完整副本 |
| `edp_wx_bt_52811_A1/` | 华为 A1 屏（768×552）固件工程，独立完整副本 |
| `edp_html/` | Web BLE 上位机（纯静态页面） |
| `edp_html/js/ota_transfer.js` | 网页端 BLE OTA 分块发送模块 |
| `edp_html/v1.5/` | 上位机旧版，保留备查 |

固件内部布局：

```
src/
  main.c                上电初始化与线程编排
  app_config.h          所有时间/阈值常量
  ble/app_ble_epd.c     BLE 广播、GATT 服务、连接管理、OTA 命令分流
  protocol/epd_protocol.c  指令解析与块传输状态机
  ota/app_ota.c         BLE OTA 状态机（仅 52832 编译）
  epd/epd_154d.c        屏幕驱动（复用 bsides 驱动核心）
  led/                  LED 显示层 + 状态策略层
  power/                空闲检测与系统休眠
  battery/              ADC 采样与低电告警
boards/my_nrf52811/     自定义板级设备树与 Kconfig
boards/my_nrf52832/     52832 自定义板级设备树（含 OTA 分区表）
```

## 硬件

MCU：

- nRF52811-QFAA（ARM Cortex-M4F，Flash 192 KB / **SRAM 仅 24 KB**，无 OTA）
- nRF52832-QFAA（ARM Cortex-M4F，Flash 512 KB / SRAM 64 KB，支持 MCUboot BLE OTA）

屏幕：GoodDisplay GDEM0154F51H，1.54 寸，200×200，**四色**（黑/白/红/黄），SPI。两颗芯片的屏幕、LED、ADC 引脚相同。

### 引脚连接

| 功能 | nRF52811 | 备注 |
|---|---|---|
| SPI MOSI | P0.08 | 屏幕数据输入 |
| SPI CLK | P0.07 | |
| CS | P0.06 | active low |
| DC | P0.05 | active high |
| RST | P0.04 | **active low**（低电平复位） |
| BUSY | P0.03 | active low |
| BAT ADC | P0.02 | 电池电压采样 |
| Status LED | P0.11 | **高电平点亮** |
| **nRESET（芯片复位）** | **P0.21** | 低有效，**必须外部上拉**；由 UICR 启用，见下节 |

> **LED 极性是易错点。** 代码统一用 `gpio_pin_set_dt()`（逻辑电平接口），因此设备树必须声明 `GPIO_ACTIVE_HIGH`。若误写 `GPIO_ACTIVE_LOW`，Zephyr 会翻转物理电平，表现为「该亮的时候灭、该灭的时候亮」——整张行为表整体取反，极难一眼看出。详见 `boards/my_nrf52811/my_nrf52811.dts` 中的注释。

### P0.21 nRESET（芯片硬件复位）

nRF52811 的复位脚**固定是 P0.21**（nRF52820/52833/52840 才是 P0.18）。默认它是普通 GPIO，需要在设备树的 UICR 节点显式启用：

```dts
&uicr {
    gpio-as-nreset;
};
```

传导链路（已逐层验证）：

```
dts 属性 → devicetree_generated.h 里 DT_N_S_soc_S_uicr_..._P_gpio_as_nreset=1
        → CMake 派生 -DNRF_CONFIG_GPIO_AS_PINRESET
        → MDK system_nrf52.c 的 SystemInit()
        → 启动时把 RESET_PIN=21 写入 UICR.PSELRESET[0]/[1]
        → NVIC_SystemReset() 自动重启一次，重启后 P0.21 = nRESET
```

启用该属性后固件 FLASH 增加约 96 B（就是 `SystemInit()` 里写 UICR 的那段代码）。

**四个必须知道的副作用：**

1. **UICR 是一次性可编程的**，写入后无法用软件改回，只能全片擦除 UICR（`nrfjprog --eraseall` / `west flash --erase`）才能取消。
2. P0.21 被永久保留给 nRESET，**不能再当 GPIO 用**（当前板子该脚空闲，无冲突）。
3. **硬件必须有外部上拉电阻**。nRESET 低有效，引脚悬空会被干扰拉低导致芯片反复复位、完全起不来。
4. 首次烧录后芯片会**自动复位一次**（MDK 写完 UICR 主动触发），属预期行为，日志里 `RESETREAS` 会相应变化，不要误判为跑飞了。

> 烧录前若芯片的 UICR 已被写过其它值，建议先 `--erase`/`--eraseall` 擦一次，否则新值可能写不进去。

### SRAM 很紧张

nRF52811 只有 24 KB SRAM，当前实测占用 **96.29%**。任何新增静态缓冲（尤其是 BLE TX buffer）前请先算内存预算。`prj.conf` 里的 `CONFIG_BT_BUF_ACL_TX_COUNT=3` 就是为此压低的值——副作用见「已知问题」。nRF52832 有 64 KB SRAM，OTA 状态机只在该目标编译。

## 编译与烧录

环境：**nRF Connect SDK v3.3.0**（内含 Zephyr v4.3.99），工具链随 NCS 安装。下面的 `west` 命令需要在 west 工作区根目录执行（例如 `E:/ncs/v3.3.0`）；`<APP>` 表示本项目 `edp_wx_bt_52811` 的绝对路径。`BOARD_ROOT` 必须显式传入应用根目录。

### nRF52811（无 OTA）

```bash
# 首次/全量构建（-p always 表示清除缓存重来）
west build -b my_nrf52811/nrf52811 --sysbuild -p always -d <APP>/build <APP> \
  -- -DBOARD_ROOT=<APP>

# 增量构建
west build -d <APP>/build

# 烧录（需接 J-Link）
west flash -d <APP>/build
```

产物在 `build/edp_wx_bt_52811/zephyr/`：

- `zephyr.hex` —— J-Link / nRF Programmer 直接烧
- `zephyr.bin` —— Bootloader / 量产烧录用

实测资源占用：`FLASH 140892 B (71.66%)`、`RAM 23664 B (96.29%)`。52811 不启用 Flash / OTA，不进入 MCUboot；网页端 OTA 按钮会保持禁用。

### nRF52832（支持 BLE OTA）

```bash
west build -b my_nrf52832/nrf52832 --sysbuild -p always -d <APP>/build_52832 <APP> \
  -- -DBOARD_ROOT=<APP> -DSB_CONF_FILE=sysbuild/sysbuild_52832.conf

# 首次烧录会同时写入 MCUboot 与初始 application
west flash -d <APP>/build_52832
```

`sysbuild/sysbuild_52832.conf` 只由上面这条命令启用；根 `sysbuild.conf` 对两个目标都只关闭旧 partition manager。**不要把 MCUboot 配置写回根 `sysbuild.conf`**，否则 52811 也会进入 MCUboot 流程。

实测资源占用：

| 镜像 | FLASH | RAM |
|---|---:|---:|
| application | 149740 B / 245672 B (60.95%) | 25928 B / 64 KB (39.56%) |
| MCUboot | 24308 B / 32 KB (74.18%) | 15336 B / 64 KB (23.40%) |

OTA 升级包路径：`build_52832/edp_wx_bt_52811/zephyr/zephyr.signed.bin`。

### 调试日志

串口已禁用，日志走 **SEGGER RTT**（`prj.conf` 开了 `CONFIG_USE_SEGGER_RTT`）。用 J-Link RTT Viewer 或：

```bash
# RTT Telnet 方式
JLinkRTTClient
```

RTT 后端配置成了 `DROP` 模式：缓冲满时丢弃新日志而不是阻塞调用者。**这是刻意的** —— 日志若阻塞 BLE 回调线程，会导致 GATT 应答超时、链路被踢掉。

## 华为 A0 / A1 屏固件（768×552）

`edp_wx_bt_52811_A0/` 与 `edp_wx_bt_52811_A1/` 是两套**独立完整工程**，分别适配华为拆机四色屏 A0（JDY79668）与 A1（JD79665），驱动参考 `inksight` 本地固件与 `atunverse/moink` 的 `epd_drv.c`。

- **分辨率**：768×552 四色 2bpp，单帧 `768×552÷4 = 105984` 字节。
- **内存约束**：整帧远超 nRF52811（24KB）/ nRF52832（64KB）RAM，因此**不缓存整帧**。网页按 MTU 分块发送，设备端把字节流重组为 192 字节/行流式写屏。
- **驱动差异**：
  - A0：短初始化序列（PSR 0x0B + TRES），隔行半屏窗口映射 + 行镜像。
  - A1：长初始化序列（0xAA 解锁等），整窗顺序直写 + 行镜像 + 0x12 后假 BUSY 补 14 秒。
- **协议**：图像长度扩为 32 位，块上限 576；驱动 ID 上报 A0=`0x14` / A1=`0x15`，网页据此自动选中华为预设（画布 `3.98_768_552`）。REFRESH 按累计写入字节判定，避免单个坏块卡死刷新。
- **上电行为**：默认初始化 EPD 后刷一次自检图（白底 + 四色块 + 文字），随即启动 BLE 广播等待网页传图；把 `APP_FEATURE_SELF_TEST_PATTERN` 设为 `0` 则不刷屏、保持上次画面。

编译命令（与 1.54 工程相同，注意 `-b` 与 `BOARD_ROOT` 指向对应工程）：

```bash
# A0 / A1 均支持 52811 与 52832
west build -b my_nrf52811/nrf52811 -p always . -- -DBOARD_ROOT=<工程绝对路径>
# 52832（带 MCUboot/OTA）
west build -b my_nrf52832/nrf52832 --sysbuild -p always . \
  -- -DBOARD_ROOT=<工程绝对路径> -DSB_CONF_FILE=sysbuild/sysbuild_52832.conf
```

#### 功能开关（A0 / A1）

两个工程共用 `src/app_config.h`，文件顶部有两个 `#define`，改成 `1` 开启 / `0` 关闭，**保存后重新编译**即可生效：

| 宏 | 默认 | 作用 |
|---|---|---|
| `APP_FEATURE_SELF_TEST_PATTERN` | `1` | 上电自检图：白底 + 黑白红黄四色块 + 文字，刷完 LED 快闪 3 下。`0` = 上电不刷屏，FLASH 省约 850 B |
| `APP_FEATURE_AUTO_POWER_OFF` | `1` | 上电 5 分钟后关闭 BLE 并进入 System OFF。`0` = 不自动关机，设备持续广播 |

两个宏都用 `#ifndef` 包裹，也可以通过构建参数临时覆盖（Zephyr 写法：`-DEXTRA_CFLAGS=-DAPP_FEATURE_AUTO_POWER_OFF=0`），不必改文件。长时间调试或做 OTA 时建议关掉自动关机，避免 5 分钟后设备突然失联。

> 基础工程 `edp_wx_bt_52811/` 未加这两个开关，仍保持原有行为。

实测资源占用（默认开启上电自检图与自动关机）：

| 工程 | 目标 | FLASH | RAM |
|---|---|---|---|
| A0 | nRF52811 | 142072 B (72.26%) | 23872 B (97.14%) |
| A0 | nRF52832 app | 150908 B (61.43%) | 26128 B (39.87%) |
| A1 | nRF52811 | 142472 B (72.47%) | 23872 B (97.14%) |
| A1 | nRF52832（无 MCUboot） | 151152 B (28.83% / 512 KB) | 26472 B (40.39%) |

> A1 的 `build/` 当前是 52832 单镜像构建（`SB_CONF_FILE=sysbuild.conf`，无 MCUboot 分区），不能用于 OTA 测试。需要 OTA 时按上文编译命令另建带 `sysbuild/sysbuild_52832.conf` 的构建目录。

## Web 上位机使用

Web Bluetooth API 只在**安全上下文**可用，所以必须走 `https://` 或本机地址（`http://localhost`、`http://127.0.0.1`）。直接双击 `index.html` 用 `file://` 打开**不行**。

```bash
cd edp_html
python -m http.server 8000
# 浏览器打开 http://localhost:8000
```

然后在 Chrome / Edge（不支持 Firefox、Safari）点「连接」，选择 `NRF_EDP_xxxx`。

若连接的是 nRF52832 OTA 固件（版本 `0x21`），页面下方「固件升级」区域会启用：选择 `zephyr.signed.bin` 后点「固件升级」即可分块升级，详见「BLE OTA」章节。

### 端侧参数

连接成功后设备会主动上报三次 RX 通知：

1. **14 字节配置帧**（见下方协议说明）
2. `FID=DONGSHAN` —— 驱动预设组
3. `mtu=244` —— 单块负载大小

页面据此自动选择「东山驱动」预设。1.54 寸四色屏对应：**驱动 `0x23`（1.54寸 四色 26P）→ 画布 200×200 → 颜色模式四色（黑白红黄）**。四色为 2bpp，一帧 = 200×200/4 = **10000 字节**。

> 烧录新固件后若搜不到设备，先到 Windows「蓝牙和设备」里**删掉旧的配对记录**再扫描。Windows 会按 MAC 缓存 GATT 数据库，固件改了属性布局后旧缓存会让服务发现失败。

## BLE 协议

### GATT 服务

| 角色 | UUID |
|---|---|
| Service | `62750001-d828-918d-fb46-b6c11c675aec` |
| RX（主机写入） | `62750002-d828-918d-fb46-b6c11c675aec` |
| TX（设备通知） | `62750003-d828-918d-fb46-b6c11c675aec` |

广播名运行时按身份地址动态生成：`NRF_EDP_XXXX`，`XXXX` 是 MAC 显示顺序的**后四位**（如 MAC `D5:B2:3A:66:16:42` → `NRF_EDP_1642`）。

> **128-bit UUID 在 Zephyr 里是小端存储**，需把 16 字节整体倒序写入。标准串 `62750001-d828-918d-fb46-b6c11c675aec` 的 BLE 字节数组应为 `ec 5a 67 1c c1 b6 46 fb 8d 91 28 d8 01 00 75 62`。中间 `b6 c1 1c 67` 段倒序是 `1c c1`（**不是 `c1 1c`**），写错会以 `...b61cc1675aec` 广播，网页端 `getPrimaryService` 直接抛 NotFound。详见 `src/ble/app_ble_epd.c` 顶部注释。

### 配置帧（连接后设备主动通知，14 字节）

```
索引  0     1     2     3     4     5     6     7     8     9    10    11    12    13
含义  ────────── 引脚配置 ──────────   驱动ID  保留  保留  ...   ...   ...   ...
示例  0x14  0x13  0x06  0x05  0x04  0x03  0x02  0x23  0xff  0xff  0x07  0x01  0x00  0xff
```

- `[0..6]` 引脚编号（依次 MOSI / CLK / CS / DC / RST / BUSY / BAT ADC）
- `[7]` 屏幕驱动 ID，`0x23` = GDEM0154F51H 1.54" 四色

### 指令

| 命令 | 码 | 说明 |
|---|---|---|
| SET_PINS | `0x00` | 引脚配置（当前实现忽略） |
| INIT | `0x01` | 初始化屏幕，并回送上述配置帧 |
| CLEAR | `0x02` | 全白清屏并刷新 |
| SEND_CMD | `0x03` | 透传屏幕命令 |
| SEND_DATA | `0x04` | 透传屏幕数据 |
| REFRESH | `0x05` | 触发刷新 |
| SLEEP | `0x06` | 屏幕进入休眠 |
| SET_TIME | `0x20` | 设置时间 |
| SET_WEEK_START | `0x21` | 设置每周起始日 |
| WRITE_IMG | `0x30` | 整帧写入（不分块） |
| WRITE_BLOCK | `0x31` | **分块写入（推荐）**，带 CRC16 校验 |
| QUERY_STATUS | `0x32` | 查询传输状态，返回缺失块 bitmap |
| RESET_TRANSFER | `0x33` | 中止当前传输会话 |

### 多图图库命令（`0x50..0x57`，仅 52832 + `CONFIG_APP_GALLERY`）

| 命令 | 码 | 载荷格式 |
|---|---|---|
| GALLERY_QUERY | `0x50` | 无，返回 `0xB2` 状态 |
| GALLERY_SET_MODE | `0x51` | `[mode:1]` 0=单图 1=轮播 |
| GALLERY_SET_INTERVAL | `0x52` | `[minutes:1]` 轮播间隔 |
| GALLERY_SET_CURRENT | `0x53` | `[index:1]` |
| GALLERY_WRITE_BEGIN | `0x54` | `[index:1]` 擦除图槽 |
| GALLERY_WRITE_BLOCK | `0x55` | `[index:1][off:2 LE][crc16:2 LE][data...]` |
| GALLERY_WRITE_END | `0x56` | `[index:1]` 提交 |
| GALLERY_ERASE_ALL | `0x57` | 无 |

状态响应 `0xB2`：`[0xB2][mode][count][current][interval][valid_mask][2B reserved]`。

### 块传输流程（`0x31`）

```
[cmd 0x31][block_id:2][total:2][cfg:1][payload:N][crc16:2]
```

- `cfg` 高 4 位：`0x00` 首块 / `0xF0` 续块；低 4 位：`0x00` 彩色层 / `0x0F` 黑白层
- 单块 payload 上限 240 字节（`EPD_PROTOCOL_MAX_PAYLOAD`），最多 512 块
- 每块带 CRC16，**校验失败的块会被丢弃但会话继续**
- 主机传完后用 `0x32 QUERY_STATUS` 查询缺失块 bitmap（64 字节），补发缺失块
- 全部收齐后固件自动调用 `REFRESH` 刷屏

## BLE OTA（仅 nRF52832）

nRF52832 OTA 固件的设备版本号是 `0x21`；nRF52811 仍是 `0x20`，没有 OTA 命令。网页只在「Web 协议 + 固件版本 ≥ 0x21 + 已连接」时启用「固件升级」按钮。

### Flash 分区

| 分区 | 起始 | 大小 | 用途 |
|---|---:|---:|---|
| `mcuboot` | `0x00000000` | 32 KB | MCUboot，overwrite-only、无密码学签名校验 |
| `image-0` (`slot0`) | `0x00008000` | 192 KB | 当前运行 application |
| `image-1` (`slot1`) | `0x00038000` | 192 KB | OTA 接收槽 |
| `gallery-storage` | `0x00068000` | 96 KB | 多图图库（5 图槽 + 元数据 A/B） |

> slot 从 240 KB 缩到 192 KB 是为图库腾出 96 KB；应用约 150 KB、升级包约 150 KB，均可放入 192 KB slot。

`SB_CONFIG_BOOT_SIGNATURE_TYPE_NONE=y` 表示关闭签名**校验**，但升级包仍必须是带 MCUboot 镜像头的 `zephyr.signed.bin`；普通 `zephyr.bin` 会被 MCUboot 拒绝。OTA 写入 `slot1`，`OTA_APPLY` 校验通过后调用 `boot_request_upgrade(1)` 并复位，再由 MCUboot 以 overwrite 模式把新镜像复制到 `slot0`。

### 网页操作

1. 用 nRF52832 OTA 固件启动设备，网页连接后日志应显示 `固件版本: 0x21`。
2. 在「固件升级」区域选择 `build_52832/edp_wx_bt_52811/zephyr/zephyr.signed.bin`。
3. 点「固件升级」。网页会请求 MTU 247，按 236 字节分块发送，等待每块 `0xB1` 确认。
4. 全部块确认后发送 `0x43 OTA_APPLY`，设备校验 CRC32、标记升级并自动重启。
5. 重新连接后可读取 TX 特征确认版本号已变为新固件的值。

> 升级包最大 192 KiB；文件不足 4 字节倍数时网页会在尾部补 `0x00`，并把补齐后的内容一起算 CRC32。升级期间不要断开蓝牙、关闭网页或让设备进入 5 分钟自动关机。若中途失败，重新连接后再传一次即可——下次 `OTA_START` 会重新擦除整个 `slot1`。

### 命令（写入 EPD RX 特征）

| 命令 | 码 | 载荷格式 |
|---|---|---|
| OTA_START | `0x40` | `[size:4 LE][crc32:4 LE][flags:1]`，flags 当前为 0 |
| OTA_BLOCK | `0x41` | `[block_id:2 LE][payload_len:2 LE][payload][crc16:2 LE]` |
| OTA_STATUS | `0x42` | 无 |
| OTA_APPLY | `0x43` | 无 |
| OTA_ABORT | `0x44` | 无 |

- 单块 payload 最大 **236 字节**，整包最大 **1024 块**；`OTA_BLOCK` 整包最长 243 字节，因此需要 MTU ≥ 246。
- CRC16 为反射多项式 `0x8408`、初值 `0xFFFF`；CRC32 为 IEEE、反射多项式 `0xEDB88320`。
- 设备按 `block_id * 236` 计算写入偏移，当前实现要求**按块号递增发送**；重复块可安全重传，乱序发送会导致整包 CRC32 校验失败。

### 通知响应（TX 通知 / RX 镜像通知）

| 响应 | 码 | 载荷 |
|---|---|---|
| 状态 | `0xB0` | `[state][result][received:2 LE][total:2 LE][image_size:4 LE]` |
| 块确认 | `0xB1` | `[block_id:2 LE][ack]` |

`state`：`0` 空闲、`1` 擦除中、`2` 接收中、`3` 应用中、`4` 错误。
`result`：`0` 成功、`1` 长度错误、`2` 状态错误、`3` CRC 错误、`4` Flash 错误、`5` 忙、`6` 校验失败。
`ack`：`0x01` 成功、`0x02` 块 CRC 错误、`0x03` 重复块、`0x04` 状态错误、`0x05` Flash 错误。

## LED 状态含义

| 场景 | LED |
|---|---|
| 上电 | 亮 **1 秒** → 熄灭（若蓝牙已连接则常亮） |
| 蓝牙连接成功 | **常亮** |
| 正在接收图片数据 | **慢闪**（500ms 翻转，约 1Hz） |
| 数据接收完成 | 恢复 **常亮**（蓝牙仍连接时） |
| 屏幕刷新完成 | 快闪 3 下 → **回到常亮**（蓝牙仍连接时） |
| 蓝牙断开 | **熄灭** |
| 5 分钟自动关机 | 断开 BLE 后 **熄灭**，随后进入 System OFF |
| 电量低（未连接时） | 告警图案：3 短闪 + 1 长闪循环 |

常量集中在 `src/app_config.h`：`LED_BOOT_ONCE_ON_MS` / `LED_RX_BLINK_INTERVAL_MS` / `LED_FLASH_ON_MS` / `LED_FLASH_OFF_MS`。

状态机由 `src/led/led_policy.c`（纯函数，给定状态选模式）+ `src/led/app_led.c`（GPIO 输出与定时）两层构成，**策略层无硬件依赖，可单独跑单元测试**。

### 实现注意事项（踩过的坑）

LED 显示层原来只在「模式发生变化」时才排工作项写引脚，而常亮/熄灭是静态模式、不会自己续排，于是**电平会残留在旧状态**。修正点：

1. 事件到达时对静态模式**同步直接写 GPIO**，不等工作项排队；
2. 快闪/慢闪的延期重排（Q 个毫秒）会**覆盖**外界刚提交的即时更新，需在 handler 末尾重新取一次当前模式，若与进入时不同就改排 0ms；
3. 上电脉冲、快闪的收尾要**直接切到新模式电平**，不能「先写灭、下次再纠回来」。

## 多图图库轮播（1.54 / 52832）

`CONFIG_APP_GALLERY=y` 时（仅 nRF52832，需 `gallery-storage` 分区），可在 Flash 中存 **最多 5 张** 200×200 四色图，按「单图 / 轮播」两种模式上电自动播放。网页「多图图库」面板负责上传与设置。

- **存储**：图库区 96 KB = 2 页元数据 A/B 双备份 + 5 个 12 KB 图槽（前 10000 B 有效）。元数据掉电保存模式、图片数、当前位置、轮播间隔；A/B 双页轮换写入，避免掉电破坏唯一副本。
- **上传**：网页把每张图缩放为 200×200、走现有四色抖动转 10000 B 2bpp，用 `0x54/0x55/0x56` 分块写入指定图槽（每块 CRC16），完成后 `0x50` 查询确认。
- **单图模式**（mode=0）：上电按保存的当前位置读图刷屏 → BLE 广播 5 分钟 → 关 BLE 进 **System OFF 深度睡眠，永不自动刷新**；按 P0.21 nRESET 复位后重新读图刷屏。
- **轮播模式**（mode=1）：上电读图刷屏 → BLE 广播 5 分钟 → 关 BLE，进入 **System ON 低功耗 + RTC 定时**（System OFF 无 RTC，无法定时唤醒）：每 `interval` 分钟唤醒读下一张刷屏、保存位置，再睡。按复位可重新连上网页改图。
- **注意**：轮播开始后 BLE 已关闭且不再广播，要改图/改设置必须按复位重新进入 5 分钟窗口。图库与 OTA 共存，OTA 升级不会擦除图库区。

## 电源管理

**当前为「上电 5 分钟自动关机」策略。** `app_power_init()` 在启动 BLE 慢速广播（间隔 2 秒）的同时，安排一个从本次启动算起的固定 5 分钟定时器；连接、传图、刷新都**不会**重置这个倒计时。到期后固件依次：断开 BLE 连接、停止广播、熄灭 LED，然后进入 nRF52 **System OFF** 深度睡眠。

下次使用时**按下 P0.21 按钮**：由于 P0.21 已配置为芯片 nRESET，这会让芯片从复位向量重新运行，而不是从 System OFF 现场恢复；随后重新广播并开启新的 5 分钟窗口。

> 注意：P0.21 的 nRESET 是**复位**输入，不是 GPIO 唤醒引脚——拉低会让芯片从头启动，不会恢复到休眠前的现场。它解决了 System OFF 后无法唤醒的问题，但蓝牙连接状态、LED 状态、未完成的传输都会随复位清空。

其它行为：

- BLE 连接空闲超过 **30 秒**（`BLE_IDLE_DISCONNECT_MS`）自动断开，随即恢复广播
- 每 60 秒采样一次电池电压，低于阈值时 LED 走低电告警图案：**3 短闪（100ms/100ms）+ 1 长闪（500ms）** 循环
- 广播间隔有两档：慢速 2 秒（`BLE_SLOW_ADV_INTERVAL_MS`）、活跃 500 毫秒（`BLE_ACTIVE_ADV_INTERVAL_MS`）

**断开后必须主动恢复广播。** BLE 从机一旦建立连接，控制器会自动停止广播，`epd_disconnected()` 里如果不重新调 `bt_le_adv_start`，设备就永久不可见。`src/ble/app_ble_epd.c` 里用 `adv_restart_work`（延时 200ms、失败每 300ms 重试、最多 10 次）处理，覆盖正常断开、空闲超时断开、对端断链、连接失败四种情形。

## 已知问题

**连接早期出现 3 次 `notify failed len=7 err=-12`（-ENOMEM）。**

发生在 Web 端读完 246 字节 TX 特征、写入 `0x01` 之后，原因是 `CONFIG_BT_BUF_ACL_TX_COUNT=3` 的 TX buffer 池被瞬时占满。传图和刷新都能正常走完，暂不影响功能。**要修需要加大 buffer，但 52811 的 SRAM 只剩约 3.7%**，必须连内存预算一起评估，不要单独调这一个数。

## License

根目录 `LICENSE` = **Apache-2.0**，适用于 `edp_wx_bt_52811/` 下本项目当前在用的自有代码（这些源文件本身也带 `SPDX-License-Identifier: Apache-2.0` 头）。

早期 beacon / BMP581 / MPU6500 阶段的未编译遗留代码已删除，随之移除了 Bosch BMP581 的 BSD-3-Clause 许可例外。完整归属与条款说明见 `NOTICE`，要点：

| 组件 | 许可 | 位置 |
|---|---|---|
| 本项目固件代码 | Apache-2.0 | `edp_wx_bt_52811/src/`、`boards/`、`sysbuild/`、`tests/` |
| Web 上位机 | **未知（待确认）** | `edp_html/` |

### ⚠️ 关于 `edp_html/` 的提醒

网页端源自社区「墨水屏日历」项目，仓库副本内**没有任何来自上游的版权或许可声明**（已全目录检索：无 LICENSE、无 SPDX 头、无版权注释）。因此它**不适用**根 LICENSE 的 Apache-2.0 条款，再分发或商用前请自行确认上游授权。若你是权利人，请开 Issue 联系，我会补齐归属或下架。

> 之所以没整体采用 MIT：固件源码已有大量 Apache-2.0 的 SPDX 头，再标 MIT 会造成声明冲突。现状是自洽的最小改动方案。
