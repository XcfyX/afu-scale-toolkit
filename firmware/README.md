# ESP32-S3 固件：体脂秤 → GitHub 私有仓库

把 `AFU-WL*` 体脂秤的每次测量，自动追加上传到你自己的 GitHub 私有仓库。
全程离线可用（断网时落本地队列，联网后补传），不需要手机、不需要 App、不需要云服务商。

```
       ┌────────────┐   BLE    ┌──────────────┐   Wi-Fi + HTTPS   ┌──────────────┐
       │  AFU-WL 秤  │ ───────▶ │  ESP32-S3    │ ────────────────▶ │ GitHub 私有仓 │
       └────────────┘  0xFFB0  │  桥接固件     │   GitHub API      │ records/*.jsonl│
                               └──────────────┘                   └──────────────┘
```

## 硬件

| 项 | 要求 |
|---|---|
| 开发板 | ESP32-S3，**16MB Flash + 8MB Octal PSRAM**（N16R8）。8MB 版本也能跑，但要改分区表 |
| 板载 RGB | WS2812，默认 GPIO48（部分第三方面板是 GPIO38，改 `config.h` 的 `RGB_LED_PIN`） |
| 按键 | 板载 BOOT（GPIO0），运行期当普通按键用 |
| 供电 | USB 5V，插充电器即可，不需要连电脑 |

## 编译与烧录

```bash
cd firmware

# 1) 填密钥
cp include/secrets.example.h include/secrets.h
#    编辑 secrets.h：Wi-Fi 账号密码、GitHub 用户名/仓库名/PAT

# 2) 编译
pio run

# 3) 烧录（端口自己看着填，别硬编码到脚本里）
pio run -t upload --upload-port COM12
```

首次编译要从 PlatformIO registry 拉工具链（≈1.1 GB），国内网络可能很慢。
如果用 Arduino IDE 装过 ESP32 Core 3.3.12，可以把
`~/.platformio/packages` 里的 `toolchain-xtensa-esp-elf` / `...-esp32s3-libs` / `tool-esptool`
替换成本机那份，省一小时。

## 行为

1. 平时只开 BLE 扫描，Wi-Fi 全程关闭（省电、也不干扰 BLE）。
2. 扫到 `AFU-WL*` → 连接 → 订阅通知 → 发握手帧（时间/身高/年龄/性别）。
3. 等「稳定体重 + 有效阻抗」，拿到后立刻断开，冷却 15 秒（让秤休眠）。
4. **60 秒静默窗口**：同一个人 60 秒内再称（比如先称体重再赤脚测体脂）会覆盖同一条记录，不会产生两条。
5. 窗口结束 → 写本地队列（LittleFS）→ 开 Wi-Fi → NTP 对时 → 追加提交到 `records/YYYY-MM.jsonl`。
6. 断网/失败 → 记录留在队列里，60 分钟后重试；时间戳会按测量时刻回推。

## 灯语

| 现象 | 含义 |
|---|---|
| 开机：白闪一下 → 红绿蓝短闪 | 自检（确认板载灯存在） |
| 白灯呼吸 | 已连接秤，正在读取 |
| 绿灯亮 2 秒 | 同步成功，记录已进仓库 |
| 黄灯闪 2 下 | 没网/失败，但记录已安全写进本地队列 |
| 红灯闪 3 下 | GitHub 认证失败（PAT 过期或权限不足） |
| 蓝/紫/绿短亮 | 按键切换身份锁（owner / member_b / guest） |
| 待机：每 4 秒一次极暗蓝闪 | 心跳，说明固件活着 |

### 板载灯不亮怎么办

代码默认同时驱动 **GPIO48**（DevKitC-1 v1.0）和 **GPIO38**（v1.1），因为这两个版本用的脚不同。

如果两个都不亮，实测过一种情况：**板子上有一颗 RGB 灯但根本不可达**——把 28 个可安全驱动的 GPIO 逐个用 WS2812 协议和普通电平两种方式都试过，一次都没亮（能排除固件问题：RMT 发送成功、无报错）。这种板子的 RGB 要么没贴装，要么挂在专用驱动电路上，软件无法控制。

替代方案是外接一颗普通 LED：

```
GPIO1 ── 220Ω~1kΩ ── LED 长脚(+)
                      LED 短脚(-) ── GND
```

然后在 `config.h` 里填 `#define STATUS_LED_PIN 1`。单色，用亮度表示状态（取 RGB 三色平均值做 PWM）。

> 注意：不要用 GPIO19/20（USB）、26–37（Flash/PSRAM）、43/44（UART0）。


短按 BOOT：身份锁在 `owner → member_b → guest → auto` 之间循环，锁定 60 秒。

## 目录

```
firmware/
├── platformio.ini
├── include/
│   ├── config.h            时序、阈值、引脚
│   ├── secrets.example.h   密钥模板
│   ├── scale_protocol.h    帧编解码
│   ├── ble_scale.h         扫描/连接/握手
│   ├── identity_matcher.h  按体重+阻抗区间判归属
│   ├── storage_queue.h     LittleFS 本地队列
│   ├── github_sync.h       GitHub Contents API 追加提交
│   ├── led_button.h        WS2812 + 按键
│   └── log.h               双路日志（USB CDC + UART0）
└── src/                    对应实现
```

## 踩过的坑（都是真机踩出来的）

1. **烧完不启动，卡在 bootloader**：很多 S3 板的 USB-JTAG 自动复位没接到 EN，
   `Hard resetting via RTS pin` 只打印不打复位。用板载 CH340 那个口烧，或者手动按 RST。
2. **跑起来的是别的固件**：16MB 分区表有两个 OTA 槽（app0 @0x10000 / app1 @0x650000），
   如果 otadata 指向 app1，你烧到 app0 的固件根本没被启动。`pio run -t erase` 整片擦除可解。
3. **体重解成 8.05kg**：`grams` 是 18 位（最大 262143），用 `uint16_t` 会把 73.6kg 截断成 8.05kg。
4. **连上却不发数据**：秤空闲时不发包，只有人站上去才推。别怀疑协议。
5. **阻抗恒为 0**：穿袜子 / 两脚并拢 → 电极没形成回路。必须赤脚、双脚分开。
6. **附近有第二台同名秤**：按名字连会连错。按 RSSI 选最强并设下限（默认 −70 dBm）。
7. **同步成功后新记录迟迟不传**：重试退避不要套用到成功路径，只有失败才退避。

## 许可

MIT
