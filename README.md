# afu-scale-toolkit

蚂蚁阿福 / 沃莱体脂秤（`AFU-WL-TZ-A1`）的**协议规格 + 跨平台客户端**。

同一个秤，同一套协议，在 **Windows / macOS / Linux / ESP32** 上都能读 —— 这才是我理解的"通用"：
不是去兼容所有品牌的秤（那需要逐家逆向），而是让一台秤的数据能被任何带蓝牙的客户端拿到。

> Reverse-engineered BLE protocol + multi-platform clients for AFU-WL* body-fat scales.
> Works on Windows / macOS / Linux (via `bleak`) and on ESP32-S3 (C++ / NimBLE).

```
                    ┌──────────────────────────┐
   AFU-WL 体脂秤 ────│  BLE 0xFFB0（本仓库协议） │
                    └───────────┬──────────────┘
                                │
        ┌───────────────────────┼────────────────────────┐
        ▼                       ▼                        ▼
  Python 客户端            ESP32-S3 固件              其他开发板 / 手机
  Windows/macOS/Linux     直连 GitHub 私有仓库        （照 docs/PROTOCOL.md 自己写）
```

## 内容

| 目录 | 说明 |
|---|---|
| [`docs/PROTOCOL.md`](docs/PROTOCOL.md) | **协议规格**：帧格式、校验、体重编码、阻抗归一化、握手帧。全部经真机抓包逐字节验证 |
| [`python/`](python/) | Python 客户端（`bleak`），支持扫描 / 称重 / 离线解帧，Windows/macOS/Linux 通用 |
| [`firmware/`](firmware/) | ESP32-S3 固件：秤 → GitHub 私有仓库，离线可用，不需要手机 |
| [`scripts/`](scripts/) | 可选的板级防误刷守卫（同机插多块 ESP32 时按 eFuse MAC 锁烧录目标） |

## 快速开始：电脑上直接读秤

```bash
cd python
pip install -e .

# 1) 先看看附近有哪些秤（会列出信号强度）
afu-scale scan

# 2) 称一次
afu-scale weigh --height 174 --age 22 --sex male
```

输出：

```
[scale] 选中 AFU-WL-TZ-A1 AA:BB:CC:DD:EE:FF (rssi -52)
[scale] 已连接，订阅通知…
[scale] 握手帧已发送：AC276B081C3B200001AE0000190100000300D086
[scale] 请站上秤（赤脚，双脚分开压住四块电极），等读数稳定…
[scale] 体重 73.90kg stable=True
[scale] 阻抗 [543.0, 486.0] 体重 73.90kg
体重 73.90 kg
阻抗 [543.0, 486.0] Ω
有效 是
```

拿到 `体重 + 阻抗` 之后，可以丢给 [bia-body-composition](https://github.com/XcfyX/bia-body-composition) 算体脂：

```bash
python ../bia-body-composition/bia.py --weight 73.9 --height 174 --age 22 --sex male --imp 543 486
```

## 离线解帧（调试用）

从日志里抓到的十六进制可以直接解，不需要秤在旁边：

```bash
afu-scale decode AC2980691F80020005400064000000000029D511
# 体重 73.60 kg（73600 g，刻度 div=2，stable=True）

afu-scale decode AC290200020501D8018068E2C20000000029D60E
# 电极 2 路，原始 [517, 472]，阻抗 [517.0, 472.0] Ω，mode=1
# 包内体重 58.05 kg
```

## 三个必须知道的坑

1. **不发握手帧就没有阻抗。** 只订阅通知、不写 `FFB1` 的话，秤只上报体重，阻抗包里的 ADC 恒为 0 —— 看起来像电极坏了。
2. **附近可能有多台同名秤。** 实测在同一位置扫到过两台 `AFU-WL-TZ-A1`（−52 / −78 dBm）。按名字连会随机连上邻居的秤，把别人家的体重记到你头上。客户端的做法是「RSSI 最强且 ≥ −70 dBm」。
3. **阻抗 0 不是"极瘦"，是没接触。** 必须赤脚、双脚分开、每只脚同时压住前后两片电极。穿袜子或两脚并拢测出来恒为 0。

4. **一台秤同时只能被一个客户端占用。** BLE 是点对点连接，ESP32 桥接固件在跑的时候，电脑端 `afu-scale weigh` 会连不上（表现为扫描扫不到，因为秤已经被连走了）。要换客户端，先把另一个断开。实测 ESP 固件的连接周期约为「连 20 秒 / 断 15 秒」，所以在间隙里偶尔能抢到，但这不可靠。

更多细节（帧偏移、校验和、`grams` 的 18 位截断坑、历史包）见 [`docs/PROTOCOL.md`](docs/PROTOCOL.md)。

## 测试

```bash
cd python && python -m unittest discover -s tests -v
```

22 个用例全部引用**真机抓包**的原始帧，包括握手帧的逐字节比对。
改协议实现前先跑一遍，别凭感觉调偏移。

## 兼容性

- 协议层：只吃字节，无依赖，可移植到任何语言/平台。
- Python 客户端：`bleak`，Windows 10+ / macOS 12+ / Linux（BlueZ）。
- 固件：ESP32-S3（16MB Flash + 8MB PSRAM，Arduino Core 3.x + NimBLE 2.x）。

已知只在 `AFU-WL-TZ-A1` 上验证过。同前缀的其他型号大概率同构，但 `device_type`（握手帧 `[1]`）和部分标志位可能不同，以你自己的抓包为准。

## 许可

MIT。协议信息来自对自有设备的抓包分析，代码为独立实现。
