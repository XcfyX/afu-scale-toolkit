# -*- coding: utf-8 -*-
"""
afu_scale.ble — 基于 bleak 的蓝牙客户端（Windows / macOS / Linux 通用）

设计要点：
  * **按信号强度挑秤**。附近可能有多台同名 AFU-WL 设备（实测遇到过隔壁邻居的），
    只取 RSSI 最强且在阈值内的一台，否则会安静地把别人家的体重记到你头上。
  * **必须先发握手帧**（时间+身高+年龄+性别），否则秤只出体重、不出阻抗。
  * 阻抗 0 不代表"很瘦"，代表电极没接触（穿袜子/脚没踩到金属片），此时不应提交测量。
"""

from __future__ import annotations

import asyncio
import time
from dataclasses import dataclass, field
from typing import Callable

from .protocol import (
    FrameError,
    PACKET_ADC,
    build_profile_frame,
    decode_adc,
    decode_weight,
    parse_frame,
)

SERVICE_UUID = "0000ffb0-0000-1000-8000-00805f9b34fb"
WRITE_UUID = "0000ffb1-0000-1000-8000-00805f9b34fb"
NOTIFY_UUID = "0000ffb2-0000-1000-8000-00805f9b34fb"

NAME_PREFIX = "AFU-WL"
DEFAULT_DEVICE_TYPE = 0x27

# 低于这个信号强度的直接忽略：多为隔壁的秤，连上也读不到你家的数据
MIN_RSSI = -70


@dataclass
class Device:
    address: str
    name: str
    rssi: int


@dataclass
class Reading:
    weight_kg: float = 0.0
    stable: bool = False
    impedances: list[float] = field(default_factory=list)
    raw_frames: list[str] = field(default_factory=list)

    @property
    def has_impedance(self) -> bool:
        return any(v > 0 for v in self.impedances)

    @property
    def is_complete(self) -> bool:
        return self.stable and self.weight_kg > 0 and self.has_impedance

    def as_dict(self) -> dict:
        return {
            "weight_kg": round(self.weight_kg, 2),
            "stable": self.stable,
            "impedances": [round(v, 1) for v in self.impedances],
            "valid": self.is_complete,
        }


def _require_bleak():
    try:
        from bleak import BleakClient, BleakScanner  # noqa: F401
    except ImportError as exc:  # pragma: no cover
        raise SystemExit(
            "缺少依赖 bleak。安装：pip install bleak"
        ) from exc
    return BleakClient, BleakScanner


async def scan(timeout: float = 8.0) -> list[Device]:
    """扫描附近所有 AFU-WL* 设备，按信号强度降序返回。"""
    _, BleakScanner = _require_bleak()

    found = await BleakScanner.discover(timeout=timeout, return_adv=True)
    devices: list[Device] = []
    for addr, (dev, adv) in found.items():
        name = adv.local_name or dev.name or ""
        if not name.startswith(NAME_PREFIX):
            continue
        devices.append(Device(address=addr, name=name, rssi=adv.rssi))
    devices.sort(key=lambda d: d.rssi, reverse=True)
    return devices


async def pick_device(timeout: float = 8.0, min_rssi: int = MIN_RSSI) -> Device | None:
    """挑一台秤：信号最强、且在阈值内。找不到返回 None。"""
    devices = [d for d in await scan(timeout) if d.rssi >= min_rssi]
    return devices[0] if devices else None


async def weigh(
    address: str | None = None,
    height_cm: int = 170,
    age: int = 30,
    sex: str = "male",
    timeout: float = 30.0,
    scan_timeout: float = 8.0,
    min_rssi: int = MIN_RSSI,
    on_log: Callable[[str], None] | None = None,
) -> Reading | None:
    """连上秤、发握手帧、等到"稳定体重 + 有效阻抗"或超时。

    :param address:  指定 MAC；留空则自动挑信号最强的那台
    :param height_cm: 身高，影响 BIA，必须与用户实际一致
    :param sex:       male / female
    :param on_log:    日志回调（默认打到 stderr）
    """
    BleakClient, _ = _require_bleak()

    def log(msg: str) -> None:
        if on_log:
            on_log(msg)

    if address is None:
        dev = await pick_device(scan_timeout, min_rssi)
        if dev is None:
            log(f"没找到信号 ≥ {min_rssi}dB 的 {NAME_PREFIX}* 设备")
            return None
        address = dev.address
        log(f"选中 {dev.name} {dev.address} (rssi {dev.rssi})")

    reading = Reading()
    done = asyncio.Event()

    def on_notify(_sender, data: bytearray) -> None:
        try:
            frame = parse_frame(bytes(data))
        except FrameError:
            return

        if frame.packet_type == PACKET_ADC:
            try:
                adc = decode_adc(frame)
            except FrameError:
                return
            if adc.adcs:
                reading.impedances = adc.adcs
            if adc.weight is not None:
                reading.weight_kg = adc.weight.weight_kg
                reading.stable = reading.stable or adc.weight.stable
            logging = adc.adcs
            log(f"阻抗 {logging} 体重 {reading.weight_kg:.2f}kg")
        else:
            try:
                w = decode_weight(frame)
            except FrameError:
                return
            if w.grams > 0:
                reading.weight_kg = w.weight_kg
                reading.stable = w.stable
                log(f"体重 {w.weight_kg:.2f}kg stable={w.stable}")

        if reading.is_complete and not done.is_set():
            done.set()

    try:
        async with BleakClient(address, timeout=20.0) as client:
            log("已连接，订阅通知…")
            await client.start_notify(NOTIFY_UUID, on_notify)

            frame = build_profile_frame(
                epoch=int(time.time()),
                height_cm=height_cm,
                age=age,
                sex_male=(sex.lower() in ("male", "m", "男", "1")),
                device_type=DEFAULT_DEVICE_TYPE,
            )
            await client.write_gatt_char(WRITE_UUID, bytearray(frame), response=False)
            log(f"握手帧已发送：{frame.hex().upper()}")
            log("请站上秤（赤脚，双脚分开压住四块电极），等读数稳定…")

            try:
                await asyncio.wait_for(done.wait(), timeout=timeout)
            except asyncio.TimeoutError:
                log(f"{timeout:.0f} 秒内没等到完整测量")

            try:
                await client.stop_notify(NOTIFY_UUID)
            except Exception:  # noqa: BLE001
                pass
    except Exception as exc:  # noqa: BLE001
        log(f"连接/读取失败：{exc}")
        return None

    return reading


def run(coro):
    """Windows 下若已有事件循环在跑（比如某些 IDE），给个明确的报错。"""
    try:
        return asyncio.run(coro)
    except RuntimeError as exc:  # pragma: no cover
        raise SystemExit(f"事件循环异常（在 Jupyter/IDE 里请用命令行运行）：{exc}") from exc
