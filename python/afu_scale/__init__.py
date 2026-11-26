# -*- coding: utf-8 -*-
"""
afu_scale — 阿福/沃莱体脂秤（AFU-WL*）跨平台客户端

同一套协议逻辑，PC（Windows/macOS/Linux）、手机、ESP32 都能用：
    - 纯协议层（protocol.py）：不依赖任何第三方库，只吃字节
    - 蓝牙层（ble.py）：基于 bleak，Windows/macOS/Linux 通用
    - 命令行（cli.py）：扫描 / 称重 / 离线解帧
"""

from .protocol import (  # noqa: F401
    HEADER,
    PACKET_ADC,
    PACKET_WEIGHT,
    Frame,
    FrameError,
    AdcSample,
    WeightSample,
    build_frame,
    build_profile_frame,
    checksum_of,
    decode_adc,
    decode_history,
    decode_weight,
    gunit_kg,
    normalize_impedance,
    parse_frame,
)

__version__ = "1.0.0"
__all__ = [
    "HEADER",
    "PACKET_ADC",
    "PACKET_WEIGHT",
    "Frame",
    "FrameError",
    "AdcSample",
    "WeightSample",
    "build_frame",
    "build_profile_frame",
    "checksum_of",
    "decode_adc",
    "decode_history",
    "decode_weight",
    "gunit_kg",
    "normalize_impedance",
    "parse_frame",
]
