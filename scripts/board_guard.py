#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
ESP32 板级防误刷守卫（board guard）

以 eFuse Base MAC 为唯一身份凭证，拒绝一切"按 COM 口号直接烧"的行为。

用法（独立 CLI）：
    python scripts/board_guard.py --check            # 只读扫描全部在线串口，打印对照表并按结论 exit
    python scripts/board_guard.py --check --port COM12
    python scripts/board_guard.py --resolve          # 只输出白名单板对应的 COM 口（供脚本拼接）

作为 PlatformIO 前置钩子（platformio.ini: extra_scripts = pre:../scripts/board_guard.py）：
    在 upload / erase / uploadfs 目标前自动校验，并把 UPLOAD_PORT 钉死到白名单板。

退出码：
    0  通过（唯一白名单板）
    1  未找到白名单板 / 匹配到黑名单 / 多块白名单板冲突
    2  环境错误（找不到 esptool、锁文件损坏等）
"""

from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

REPO_ROOT_OVERRIDE: str | None = None


def repo_root() -> Path:
    """SCons 环境下没有 __file__，由 scons_main 通过 PROJECT_DIR 注入。"""
    if REPO_ROOT_OVERRIDE:
        return Path(REPO_ROOT_OVERRIDE)
    return Path(__file__).resolve().parent.parent


def lock_file() -> Path:
    return repo_root() / ".esp-board-lock.json"

MAC_RE = re.compile(r"MAC:\s*([0-9a-fA-F]{2}(?:[:-][0-9a-fA-F]{2}){5})")

EXIT_OK = 0
EXIT_BLOCKED = 1
EXIT_ENV = 2


# ---------------------------------------------------------------------------
# 基础
# ---------------------------------------------------------------------------
def norm_mac(mac: str) -> str:
    return mac.strip().lower().replace("-", ":")


def load_lock() -> dict:
    path = lock_file()
    if not path.exists():
        raise FileNotFoundError(f"缺少板级锁文件: {path}")
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def find_esptool() -> str | None:
    cands: list[str] = []
    if os.environ.get("ESPTOOL"):
        cands.append(os.environ["ESPTOOL"])
    home = Path.home()
    cands += [
        str(home / ".platformio" / "packages" / "tool-esptool" / "esptool.exe"),
        str(home / ".platformio" / "packages" / "tool-esptool" / "esptool"),
    ]
    for name in ("esptool", "esptool.exe", "esptool.py"):
        found = shutil.which(name)
        if found:
            cands.append(found)
    for c in cands:
        if c and Path(c).exists():
            return c
    return None


def list_ports() -> list[dict]:
    """只返回真实 USB 串口（蓝牙虚拟串口没有 VID，直接排除）。"""
    ports: list[dict] = []
    try:
        import serial.tools.list_ports as lp  # type: ignore

        for p in lp.comports():
            if p.vid is None:
                continue
            ports.append({"port": p.device, "desc": p.description or "", "hwid": p.hwid or ""})
        if ports:
            return ports
    except Exception:
        pass

    # 兜底：注册表（不依赖 pyserial）
    try:
        import winreg

        key = winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"HARDWARE\DEVICEMAP\SERIALCOMM")
        i = 0
        while True:
            try:
                name, val, _ = winreg.EnumValue(key, i)
                i += 1
                if str(val).upper().startswith("COM"):
                    ports.append({"port": str(val), "desc": str(name), "hwid": ""})
            except OSError:
                break
    except Exception:
        pass
    return ports


def read_mac(esptool: str, port: str, timeout: int = 30) -> tuple[str | None, str]:
    """只读：read-mac。会把芯片切到 bootloader 再硬复位，不写 Flash / NVS。"""
    cmd = [
        esptool,
        "--chip", "esp32s3",
        "-p", port,
        "-b", "115200",
        "--before", "default-reset",
        "--after", "hard-reset",
        "read-mac",
    ]
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, errors="replace", timeout=timeout)
    except subprocess.TimeoutExpired:
        return None, "timeout"
    except Exception as exc:  # noqa: BLE001
        return None, str(exc)

    m = MAC_RE.search((r.stdout or "") + (r.stderr or ""))
    if m:
        return norm_mac(m.group(1)), "ok"

    tail = ((r.stdout or "") + (r.stderr or "")).strip().splitlines()
    msg = tail[-1] if tail else "no output"
    return None, msg[:90]


# ---------------------------------------------------------------------------
# 扫描
# ---------------------------------------------------------------------------
def scan(esptool: str, only_port: str | None = None) -> tuple[list[dict], str, set[str]]:
    lock = load_lock()
    allowed = norm_mac(lock["allowed_efuse_mac"])
    forbidden = {norm_mac(x["mac"]) for x in lock.get("forbidden_efuse_macs", [])}

    targets = list_ports()
    if only_port:
        targets = [t for t in targets if t["port"].upper() == only_port.upper()] or [
            {"port": only_port.upper(), "desc": "(手动指定)", "hwid": ""}
        ]

    rows = []
    for t in targets:
        mac, status = read_mac(esptool, t["port"])
        if mac is None:
            verdict = "unreadable"
        elif mac == allowed:
            verdict = "ALLOWED"
        elif mac in forbidden:
            verdict = "FORBIDDEN"
        else:
            verdict = "unknown"
        rows.append({**t, "mac": mac, "status": status, "verdict": verdict})
    return rows, allowed, forbidden


def print_table(rows: list[dict], allowed: str) -> None:
    print("")
    print(f"{'COM':<8} {'eFuse Base MAC':<20} {'判定':<10} 说明")
    print("-" * 88)
    for r in rows:
        mac = r["mac"] or f"<{r['status']}>"
        note = r["desc"] or r["hwid"]
        print(f"{r['port']:<8} {mac:<20} {r['verdict']:<10} {note}")
    print("-" * 88)
    print(f"白名单（.esp-board-lock.json allowed_efuse_mac）= {allowed}")
    print("")


def decide(rows: list[dict]) -> tuple[int, str | None, str]:
    allowed_rows = [r for r in rows if r["verdict"] == "ALLOWED"]
    forbidden_rows = [r for r in rows if r["verdict"] == "FORBIDDEN"]

    if len(allowed_rows) > 1:
        ports = ", ".join(r["port"] for r in allowed_rows)
        return EXIT_BLOCKED, None, f"冲突：检测到 {len(allowed_rows)} 块白名单板（{ports}），拒绝烧录"
    if not allowed_rows:
        if forbidden_rows:
            ports = ", ".join(r["port"] for r in forbidden_rows)
            return EXIT_BLOCKED, None, f"只找到黑名单板（{ports}），白名单板不在线，拒绝烧录"
        return EXIT_BLOCKED, None, "没有找到白名单板（可能未插、被占用或端口读不到 MAC），拒绝烧录"

    port = allowed_rows[0]["port"]
    warn = ""
    if forbidden_rows:
        warn = "；已忽略黑名单板 " + ", ".join(r["port"] for r in forbidden_rows)
    return EXIT_OK, port, f"匹配成功：{port}{warn}"


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------
def cli_main(argv: list[str]) -> int:
    only_port = None
    mode = "--check"
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "--port" and i + 1 < len(argv):
            only_port = argv[i + 1]
            i += 2
            continue
        if a in ("--check", "--resolve"):
            mode = a
        i += 1

    esptool = find_esptool()
    if not esptool:
        print("[guard] 找不到 esptool，无法读取 eFuse MAC", file=sys.stderr)
        return EXIT_ENV
    try:
        rows, allowed, _ = scan(esptool, only_port)
    except Exception as exc:  # noqa: BLE001
        print(f"[guard] 扫描失败: {exc}", file=sys.stderr)
        return EXIT_ENV

    if mode == "--resolve":
        code, port, msg = decide(rows)
        if code != EXIT_OK:
            print(f"[guard] {msg}", file=sys.stderr)
            return code
        print(port)
        return EXIT_OK

    print_table(rows, allowed)
    code, port, msg = decide(rows)
    print(f"[guard] {msg}")
    if code != EXIT_OK:
        print("[guard] 已中止：未执行任何烧录 / 擦除 / 写入操作", file=sys.stderr)
    return code


# ---------------------------------------------------------------------------
# PlatformIO 前置钩子
# ---------------------------------------------------------------------------
def scons_main(env) -> None:  # noqa: ANN001
    global REPO_ROOT_OVERRIDE
    REPO_ROOT_OVERRIDE = str(Path(env.subst("$PROJECT_DIR")).resolve().parent)

    targets = set(COMMAND_LINE_TARGETS)  # type: ignore[name-defined]  # noqa: F821
    if not ({"upload", "erase", "uploadfs", "erase_fs"} & targets):
        return

    esptool = find_esptool()
    if not esptool:
        sys.stderr.write("\n[guard] 找不到 esptool，中止\n")
        env.Exit(EXIT_ENV)
        return

    requested = env.subst("$UPLOAD_PORT").strip()
    try:
        rows, allowed, _ = scan(esptool, requested or None)
    except Exception as exc:  # noqa: BLE001
        sys.stderr.write(f"\n[guard] 扫描失败: {exc}\n")
        env.Exit(EXIT_ENV)
        return

    print_table(rows, allowed)
    code, port, msg = decide(rows)
    print(f"[guard] {msg}")

    if code != EXIT_OK:
        sys.stderr.write("[guard] 已中止：未执行任何烧录 / 擦除 / 写入操作\n")
        env.Exit(code)
        return

    if requested and requested.upper() != port.upper():
        sys.stderr.write(f"[guard] 你指定的是 {requested}，但那是另一块板；已强制改用 {port}\n")

    env.Replace(UPLOAD_PORT=port)
    print(f"[guard] UPLOAD_PORT 已钉死为 {port}（MAC {allowed}）\n")


try:
    Import("env")  # type: ignore[name-defined]  # noqa: F821

    _IN_SCONS = True
except Exception:
    _IN_SCONS = False

if _IN_SCONS:
    scons_main(env)  # type: ignore[name-defined]  # noqa: F821
elif __name__ == "__main__":
    sys.exit(cli_main(sys.argv[1:]))
