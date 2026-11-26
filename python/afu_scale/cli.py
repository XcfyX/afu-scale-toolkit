# -*- coding: utf-8 -*-
"""afu_scale.cli — 命令行入口

    afu-scale scan                 # 扫描附近的 AFU-WL 秤
    afu-scale weigh --height 174 --age 22 --sex male
    afu-scale weigh --address AA:BB:CC:DD:EE:FF --json
    afu-scale decode AC2980691F80020005400064000000000029D511
"""

from __future__ import annotations

import argparse
import json
import sys

from . import __version__
from .protocol import (
    FrameError,
    decode_adc,
    decode_history,
    decode_weight,
    parse_frame,
)


def _cmd_scan(args) -> int:
    from .ble import run, scan

    devices = run(scan(args.timeout))
    if not devices:
        print("没扫到 AFU-WL* 设备。确认秤已唤醒（踩一下或用 App 连一下）后重试。")
        return 1
    print(f"{'地址':<20} {'信号':>6}  名称")
    for d in devices:
        flag = "" if d.rssi >= args.min_rssi else "  ← 信号太弱，不建议使用"
        print(f"{d.address:<20} {d.rssi:>4} dBm  {d.name}{flag}")
    return 0


def _cmd_weigh(args) -> int:
    from .ble import run, weigh

    def log(msg: str) -> None:
        print(f"[scale] {msg}", file=sys.stderr)

    reading = run(
        weigh(
            address=args.address,
            height_cm=args.height,
            age=args.age,
            sex=args.sex,
            timeout=args.timeout,
            min_rssi=args.min_rssi,
            on_log=None if args.quiet else log,
        )
    )
    if reading is None:
        return 1

    out = reading.as_dict()
    if args.json:
        print(json.dumps(out, ensure_ascii=False))
    else:
        print(f"体重 {out['weight_kg']:.2f} kg")
        print(f"阻抗 {out['impedances']} Ω")
        print(f"有效 {'是' if out['valid'] else '否（阻抗为 0，多半是没赤脚踩到电极）'}")
    return 0 if out["valid"] else 2


def _cmd_decode(args) -> int:
    """离线解帧：抓包/日志里的十六进制直接丢进来。"""
    raw_str = args.hex.replace(" ", "").replace(":", "")
    try:
        raw = bytes.fromhex(raw_str)
    except ValueError:
        print(f"不是合法十六进制：{args.hex}", file=sys.stderr)
        return 2

    try:
        frame = parse_frame(raw)
    except FrameError as exc:
        print(f"解析失败：{exc}", file=sys.stderr)
        return 1

    print(f"包类型 0x{frame.packet_type:02X}  序号 {frame.seq}  group {frame.group}")
    print(f"原始 {frame.raw.hex().upper()}")

    try:
        if frame.is_weight:
            w = decode_weight(frame)
            print(f"体重 {w.weight_kg:.2f} kg（{w.grams} g，刻度 div={w.kg_division}，stable={w.stable}）")
        elif frame.is_adc:
            a = decode_adc(frame)
            print(f"电极 {a.count} 路，原始 {a.raw}，阻抗 {a.adcs} Ω，mode={a.mode}")
            if a.weight:
                print(f"包内体重 {a.weight.weight_kg:.2f} kg")
        elif frame.is_history:
            h = decode_history(frame)
            print(f"历史记录：{h['weight'].weight_kg:.2f} kg @ epoch {h['timestamp']}，ADC {h['adcs']}")
        else:
            print("未知包类型，仅打印原始字节")
    except FrameError as exc:
        print(f"字段解析失败：{exc}", file=sys.stderr)
        return 1
    return 0


def main(argv=None) -> int:
    p = argparse.ArgumentParser(prog="afu-scale", description="阿福/沃莱体脂秤（AFU-WL*）客户端")
    p.add_argument("--version", action="version", version=f"afu-scale {__version__}")
    sub = p.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("scan", help="扫描附近设备")
    s.add_argument("--timeout", type=float, default=8.0)
    s.add_argument("--min-rssi", type=int, default=-70)
    s.set_defaults(func=_cmd_scan)

    w = sub.add_parser("weigh", help="连接并读取一次测量")
    w.add_argument("--address", help="秤的蓝牙地址（留空自动挑信号最强的）")
    w.add_argument("--height", type=int, required=True, help="身高 cm")
    w.add_argument("--age", type=int, required=True, help="年龄")
    w.add_argument("--sex", default="male", choices=["male", "female"], help="性别")
    w.add_argument("--timeout", type=float, default=30.0, help="等待测量的秒数")
    w.add_argument("--min-rssi", type=int, default=-70)
    w.add_argument("--json", action="store_true")
    w.add_argument("--quiet", action="store_true")
    w.set_defaults(func=_cmd_weigh)

    d = sub.add_parser("decode", help="离线解码一帧（十六进制）")
    d.add_argument("hex", help="如 AC2980691F80020005400064000000000029D511")
    d.set_defaults(func=_cmd_decode)

    args = p.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main())
