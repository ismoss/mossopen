#!/usr/bin/env python3
"""Reset the chip over USB-Serial-JTAG.

中文：这块板（小纸 Pico）的 EN 由 PMU(CW32) 控制，esptool 的 RTS 复位够不到芯片；写完镜像后芯片会停在 ROM 下载模式
（屏幕黑、串口静默）。本脚本发一次 USB-Serial-JTAG 复位脉冲，让芯片重新从 flash 启动。可选继续读串口日志。

English: this board's (Read Pico) EN belongs to the PMU (CW32), so esptool's RTS reset never reaches the chip; after a
flash the chip stays in the ROM loader (black screen, silent port). This script sends one USB-Serial-JTAG reset pulse so
the chip starts the app again, and can keep reading the console at the same time.

用法 / Usage:
    python tools/jtag_reset.py [--port COM3] [--read SECONDS] [--out FILE]
"""

import argparse
import os
import sys
import time

import serial


def main() -> int:
    parser = argparse.ArgumentParser(description="USB-Serial-JTAG reset pulse and optional console capture")
    parser.add_argument("--port", default="COM3", help="serial port of the device (default COM3)")
    parser.add_argument("--read", type=float, default=0.0, help="seconds of console to read after the reset (0 = none)")
    parser.add_argument("--out", default="", help="also append the console to this file")
    args = parser.parse_args()

    try:
        # exclusive：设备在跑 app 时别的进程可能已经占着口
        # exclusive: the app may hold the port if another tool opened it
        ser = serial.Serial(args.port, 115200, timeout=0.5, exclusive=True)
    except Exception as exc:  # noqa: BLE001 - 报错原文给用户 / show the original error
        print(f"could not open {args.port}: {exc}")
        return 1

    # USB-Serial-JTAG 复位：先把芯片压在复位里，再放开。
    # USB-Serial-JTAG reset: hold the chip in reset, then release it.
    ser.dtr = False
    ser.rts = True
    time.sleep(0.15)
    ser.dtr = True
    ser.rts = False
    print("reset pulse sent")

    if args.read > 0:
        out = open(args.out, "w", encoding="utf-8") if args.out else None
        deadline = time.time() + args.read
        try:
            while time.time() < deadline:
                chunk = ser.read(4096)
                if not chunk:
                    continue
                text = chunk.decode("utf-8", errors="replace")
                sys.stdout.write(text)
                sys.stdout.flush()
                if out:
                    out.write(text)
                    out.flush()
        finally:
            if out:
                out.close()

    ser.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())