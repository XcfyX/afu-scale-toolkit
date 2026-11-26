# -*- coding: utf-8 -*-
"""
afu_scale.protocol — 阿福/沃莱体脂秤（AFU-WL*）的纯协议层

不依赖蓝牙、不依赖第三方库，输入输出都是字节，方便在 PC / 手机 / 开发板上复用，
也方便离线拿抓到的原始帧做回归测试。

帧格式（B21 系列，20 字节通知）：

    [0]     0xAC                     帧头
    [1]     序号                       bit7 = 1 表示设备报错
    [2..17] 负载 16 字节
    [18]    包类型                     0xD5 体重 / 0xD6 阻抗 / 0xD8 历史
    [19]    (group << 5) | checksum   checksum = sum([2..18]) & 0x1F

**注意负载偏移**：设备下发的是 20 字节，但解析时的"负载"是把它重组成
18 字节的 payload —— payload[0] = raw[1]，payload[17] = group。
直接用 raw 的偏移去读会整体错一位，5 路电极帧会差 0.2kg。

体重字段（u32 大端，位于 raw[2..5]）：

    bit 31     稳定标志
    bit 21-23  lb 刻度
    bit 18-20  kg 刻度（0/1/2 见 gunit_kg）
    bit 0-17   克数（0..262143）

完整说明见仓库 docs/PROTOCOL.md。
"""

from __future__ import annotations

from dataclasses import dataclass, field

HEADER = 0xAC
PACKET_WEIGHT = 0xD5
PACKET_ADC = 0xD6
PACKET_HISTORY = 0xD8
PACKET_LEN = 20

# 通知特征值给的 payload 视图长度（raw[1..18] 共 18 字节）
PAYLOAD_LEN = 18


class FrameError(ValueError):
    """帧不合法（长度、帧头、校验和）。"""


# ---------------------------------------------------------------------------
# 基础
# ---------------------------------------------------------------------------
def _be16(b: bytes, off: int) -> int:
    return (b[off] << 8) | b[off + 1]


def _be32(b: bytes, off: int) -> int:
    return (b[off] << 24) | (b[off + 1] << 16) | (b[off + 2] << 8) | b[off + 3]


def checksum_of(raw: bytes) -> int:
    """校验和覆盖 raw[2..18]。"""
    return sum(raw[2:19]) & 0x1F


def _py_get_int(value: float) -> int:
    """与固件/官方 App 一致的取整：小数部分 >= .9 时进一。"""
    whole = int(value)
    tens = int(value * 10) % 10
    if tens < 0:
        tens += 10
    return whole + 1 if tens >= 9 else whole


def gunit_kg(grams: int, division: int) -> float:
    """把克数按秤的刻度换算成 kg。

    division 描述这台秤的显示精度（0.01kg / 0.05kg / 0.1kg ...），
    不能简单 grams/1000，否则 0.05 刻度的秤会到处是尾数。
    """
    value = grams / 1000.0

    if division == 0:
        return int((_py_get_int(value * 1000) + 5) / 10.0) / 100.0
    if division == 1:
        raw = _py_get_int(value * 1000)
        if raw % 10 == 9:
            raw += 10
        scaled = int(raw / 10.0)
        if scaled % 2:
            scaled += 1
        return scaled / 100.0
    if division == 2:
        raw = int((_py_get_int(value * 1000) + 20) / 10.0)
        scaled = (raw // 10) * 10 + 5 if raw % 10 >= 5 else (raw // 10) * 10
        return scaled / 100.0
    if division == 3:
        return int((_py_get_int(value * 100) + 5) / 10.0) / 10.0
    if division == 4:
        raw = _py_get_int(value * 100)
        if raw % 10 == 9:
            raw += 10
        scaled = int(raw / 10.0)
        if scaled % 2:
            scaled += 1
        return scaled / 10.0
    # 5..7：0.1kg 精度
    return round(value * 10) / 10.0


# ---------------------------------------------------------------------------
# 解析
# ---------------------------------------------------------------------------
@dataclass
class Frame:
    seq: int
    raw: bytes
    payload: bytes          # 18 字节，raw[1..18]
    group: int
    packet_type: int
    checksum_ok: bool
    error: bool

    @property
    def is_weight(self) -> bool:
        return self.packet_type == PACKET_WEIGHT

    @property
    def is_adc(self) -> bool:
        return self.packet_type == PACKET_ADC

    @property
    def is_history(self) -> bool:
        return self.packet_type == PACKET_HISTORY


@dataclass
class WeightSample:
    weight_kg: float
    grams: int
    stable: bool
    kg_division: int
    mode: int = 0        # payload[5]，含义未确认，实测多为 0
    alg_type: int = 0    # payload[16]，算法/机型标识，实测 0x29


@dataclass
class AdcSample:
    count: int
    raw: list[int] = field(default_factory=list)      # 未归一化的 16 位原值
    adcs: list[float] = field(default_factory=list)   # 归一化后的阻抗（欧姆）
    mode: int = 0
    weight: WeightSample | None = None

    @property
    def has_weight(self) -> bool:
        return self.weight is not None

    @property
    def has_impedance(self) -> bool:
        return any(v > 0 for v in self.adcs)


def parse_frame(raw: bytes) -> Frame:
    """校验并切出一帧。不合法直接抛 FrameError，调用方决定是丢弃还是报错。"""
    if len(raw) < PACKET_LEN:
        raise FrameError(f"长度不足: {len(raw)} < {PACKET_LEN}")
    if raw[0] != HEADER:
        raise FrameError(f"帧头不对: 0x{raw[0]:02X}")
    if raw[1] & 0x80:
        raise FrameError("设备报错帧")

    expect = checksum_of(raw)
    actual = raw[19] & 0x1F
    if expect != actual:
        raise FrameError(f"校验和不符: 期望 0x{expect:02X} 实际 0x{actual:02X}")

    return Frame(
        seq=raw[1],
        raw=bytes(raw[:PACKET_LEN]),
        payload=bytes(raw[1:19]),   # 18 字节
        group=raw[19] >> 5,
        packet_type=raw[18],
        checksum_ok=True,
        error=False,
    )


def decode_weight_fields(encoded: int, mode: int = 0, alg_type: int = 0) -> WeightSample:
    grams = encoded & 0x3FFFF
    kg_division = (encoded >> 18) & 0x07
    return WeightSample(
        weight_kg=gunit_kg(grams, kg_division),
        grams=grams,
        stable=bool(encoded & 0x80000000),
        kg_division=kg_division,
        mode=mode,
        alg_type=alg_type,
    )


def decode_weight(frame: Frame) -> WeightSample:
    if not frame.is_weight:
        raise FrameError(f"不是体重包: 0x{frame.packet_type:02X}")
    return decode_weight_fields(_be32(frame.raw, 2), mode=frame.payload[5],
                                alg_type=frame.payload[16])


def normalize_impedance(raw: list[int], weight_kg: float | None) -> list[float]:
    """把原始 ADC 值换算成欧姆。

    - 5 路电极：按固定顺序重排（实测秤给的是 [4,0,1,2,3]）；
    - 单值 >= 1500：秤做了压缩编码，需要用体重反解，否则算出来是天文数字。
    """
    if not raw:
        return []

    if len(raw) == 5:
        order = [4, 0, 1, 2, 3]
        return [round(float(raw[i]) * 100) / 100 for i in order]

    out = []
    for v in raw:
        val = float(v)
        if val >= 1500.0 and weight_kg and weight_kg > 0:
            val = (((val - 1000.0) + (weight_kg * 10.0) * -0.4) / 0.6) / 10.0
        out.append(round(val * 100) / 100)
    return out


def decode_adc(frame: Frame) -> AdcSample:
    """解析阻抗包（0xD6）。

    实测字节布局（以 `AC290200020501D8018068E2C20000000029D60E` 为例）::

        payload[0]    序号
        payload[1]    电极路数 count
        payload[2]    保留字节，**跳过**（这里踩过坑：从 payload[2] 开始读会整体错一位）
        payload[3..]  count 个 u16 大端，原始 ADC
        payload[3+2c] mode
        payload[3+2c+1] mode==1 时跟一个 u32 体重
    """
    if not frame.is_adc:
        raise FrameError(f"不是阻抗包: 0x{frame.packet_type:02X}")

    p = frame.payload
    count = p[1]
    if count == 0 or count > 5:
        raise FrameError(f"电极路数异常: {count}")

    off = 3
    raw: list[int] = []
    for _ in range(count):
        if off + 2 > len(p):
            raise FrameError("阻抗数据被截断")
        raw.append(_be16(p, off))
        off += 2

    sample = AdcSample(count=count, raw=raw)
    if off >= len(p):
        raise FrameError("缺少 mode 字节")
    sample.mode = p[off]
    off += 1

    if sample.mode == 1 and off + 4 <= len(p):
        sample.weight = decode_weight_fields(_be32(p, off))

    weight = sample.weight.weight_kg if sample.weight else None
    sample.adcs = normalize_impedance(raw, weight)
    return sample


def decode_history(frame: Frame) -> dict:
    """历史记录包（0xD8）。秤连上后会把存着的记录一条条推出来。"""
    p = frame.payload
    device_type = p[0]
    history_type = p[1]
    event = {
        "device_type": device_type,
        "history_type": history_type,
        "timestamp": _be32(p, 2),
        "weight": decode_weight_fields(_be32(p, 6)),
        "adcs": [_be16(p, 10), _be16(p, 12)],
    }
    return event


# ---------------------------------------------------------------------------
# 组包（下行）
# ---------------------------------------------------------------------------
def build_profile_frame(
    epoch: int,
    tz_offset_minutes: int = 480,
    unit: int = 0,
    user_index: int = 1,
    height_cm: int = 170,
    age: int = 30,
    sex_male: bool = True,
    target_kg: float = 0.0,
    function_flags: int = 0x03,
    device_type: int = 0x27,
) -> bytes:
    """组握手帧：把时间 + 身高 + 年龄 + 性别 + 功能位写给秤。

    不发这一帧，秤只会有体重、不会出阻抗 —— 这是实测结论，不是可选项。

    实测校验过的字节布局（以发送 `AC276B081C3B200001AE0000190100000300D086` 为例）::

        [0]      0xAC
        [1]      device_type 0x27（不是序号，这里被复用成设备类型）
        [2..5]   epoch，大端
        [6]      时区，单位 15 分钟（东八区 = 32 = 0x20）
        [7]      单位 0=kg 1=lb 2=斤
        [8]      秤上的用户序号
        [9]      身高 cm（0xAE = 174）
        [10..11] 预设体重（多数秤不用，0）
        [12]     年龄（0x19 = 25）
        [13]     性别 1=男 2=女
        [14..15] 目标体重（0）
        [16]     功能位 0x03：bit0 阻抗测量，bit1 心率
        [17]     0x00
        [18]     0xD0（常量，未见变化）
        [19]     校验和 = sum([2..18]) & 0xFF
                 ↑ 注意是整个字节相加后取低 8 位，不是通知帧那种 & 0x1F

    性别是 1/2 而不是 1/0；把女性写成 0 时秤不会报错，但 BIA 结果会按男性算。
    """
    buf = bytearray(20)
    buf[0] = HEADER
    buf[1] = device_type & 0xFF

    tz_quarters = int(tz_offset_minutes // 15) & 0xFF
    buf[2:6] = int(epoch).to_bytes(4, "big")
    buf[6] = tz_quarters

    buf[7] = unit & 0xFF
    buf[8] = user_index & 0xFF
    buf[9] = int(height_cm) & 0xFF

    buf[10] = 0  # 预设体重高字节
    buf[11] = 0

    buf[12] = int(age) & 0xFF
    buf[13] = 1 if sex_male else 2

    target_raw = min(int(target_kg / 0.05), 0xFFFF) if target_kg > 0 else 0
    buf[14] = (target_raw >> 8) & 0xFF
    buf[15] = target_raw & 0xFF

    buf[16] = function_flags & 0xFF
    buf[17] = 0x00
    buf[18] = 0xD0

    buf[19] = sum(buf[2:19]) & 0xFF
    return bytes(buf)


def build_frame(packet_type: int, payload16: bytes, seq: int = 0, group: int = 0) -> bytes:
    """通用组包（测试/实验用）。payload16 必须是 16 字节。"""
    if len(payload16) != 16:
        raise FrameError("负载必须是 16 字节")
    raw = bytearray(20)
    raw[0] = HEADER
    raw[1] = seq & 0x7F
    raw[2:18] = payload16
    raw[18] = packet_type & 0xFF
    raw[19] = ((group & 0x07) << 5) | (sum(raw[2:19]) & 0x1F)
    return bytes(raw)
