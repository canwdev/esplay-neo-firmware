#!/usr/bin/env python3
"""ESPlay Micro 启动冒烟自动化验证。

用法（建议使用 ESP-IDF 的 Python，内置 pyserial / esptool）：
  python docs/verify_device.py --port COM6
  python docs/verify_device.py --port COM6 --flash
  python docs/verify_device.py --port COM6 --cycles 5 --hold-ms 1500

每次循环会通过 CH340 的 DTR/RTS 复位 ESP32，捕获串口日志并校验：
  1. 启动到达 launcher 的 `LAUNCHER_READY` 标记；
  2. SD 卡挂载成功（`Storage mounted`）；
  3. PSRAM 可用且达到阈值（默认 >= 3072 KB）；
  4. 剩余内部堆满足阈值（默认 >= 512 KB）；
  5. 就绪后继续运行 hold-ms 毫秒无 panic / 重启。

该脚本只做“无需人工按键”的设备端启动健康验证；UI 交互回归可在 PC 模拟器上进行。
"""

import argparse
import os
import re
import subprocess
import sys
import time

try:
    import serial
except ImportError:
    print("错误：缺少 pyserial。请使用 ESP-IDF Python 运行，或 pip install pyserial")
    sys.exit(2)

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BIN = os.path.join(REPO_ROOT, "launcher", "build", "launcher.bin")

FATAL_RE = re.compile(
    r"(Guru Meditation|Backtrace:|ESP_ERROR_CHECK failed|abort\(\)|"
    r"Rebooting\.\.\.|panic'ed|assert failed)",
    re.IGNORECASE,
)


def reset_and_capture(port, baud, timeout, hold_ms, reset_pulse_s=0.12):
    ser = serial.Serial(port, baud, timeout=0.05)
    try:
        # Classic ESP32 auto-reset circuit (matches esptool hard reset).
        ser.setDTR(False)
        ser.setRTS(True)
        time.sleep(reset_pulse_s)
        ser.setRTS(False)
        ser.setDTR(False)

        start = time.time()
        ready_at = None
        buf = bytearray()
        while True:
            now = time.time()
            if now - start >= timeout:
                break
            data = ser.read(4096)
            if data:
                buf += data
                if ready_at is None and b"LAUNCHER_READY" in buf:
                    ready_at = now
                if ready_at is not None and (now - ready_at) * 1000.0 >= hold_ms:
                    break
            if ready_at is None and (now - start) * 1000.0 > timeout * 1000.0:
                break
        return bytes(buf).decode("utf-8", errors="replace")
    finally:
        ser.close()


def verify_log(text, min_psram_kb, min_heap_kb):
    errors = []

    ready_matches = list(re.finditer(r"LAUNCHER_READY\s+page=(\d+)\s+free_heap=(\d+)KB\s+psram=(\d+)KB", text))
    if not ready_matches:
        errors.append("未找到 LAUNCHER_READY 就绪标记")
        return errors

    if ready_matches[0].start() >= 0:
        page = int(ready_matches[0].group(1))
        free_kb = int(ready_matches[0].group(2))
        psram_kb = int(ready_matches[0].group(3))
        if page != 0:
            errors.append(f"启动后页面不是主页 (page={page})")
        if free_kb < min_heap_kb:
            errors.append(f"剩余内部堆过低: {free_kb} KB < {min_heap_kb} KB")
        if psram_kb < min_psram_kb:
            errors.append(f"PSRAM 可用容量过低: {psram_kb} KB < {min_psram_kb} KB")

    if "Storage mounted" not in text:
        errors.append("SD 卡未挂载成功（未出现 Storage mounted）")
    if "Hardware init ok" not in text:
        errors.append("未找到 Hardware init ok 标记")

    # Any panic/fatal after startup is a failure.
    fatal = FATAL_RE.search(text)
    if fatal:
        errors.append(f"日志出现致命错误: {fatal.group(1)}")

    # Detect reset loop after the first reset banner.
    resets = len(re.findall(r"rst:0x[0-9a-fA-F]+", text))
    if resets > 1:
        errors.append(f"检测到重复重启（rst 出现 {resets} 次）")

    return errors


def flash_app(port, baud, bin_path):
    if not os.path.exists(bin_path):
        print(f"错误：找不到固件 {bin_path}")
        sys.exit(2)
    cmd = [
        sys.executable, "-m", "esptool", "--chip", "esp32", "-p", port,
        "-b", str(baud), "write_flash", "0x10000", bin_path,
    ]
    print("烧录 launcher 应用分区：", " ".join(cmd))
    subprocess.check_call(cmd)


def main():
    parser = argparse.ArgumentParser(description="ESPlay Micro 启动自动化验证")
    parser.add_argument("--port", default="COM6", help="串口号（默认 COM6）")
    parser.add_argument("--baud", type=int, default=115200, help="串口波特率")
    parser.add_argument("--flash-baud", type=int, default=460800, help="烧录波特率")
    parser.add_argument("--cycles", type=int, default=3, help="复位启动次数")
    parser.add_argument("--timeout", type=float, default=10.0, help="单次启动超时（秒）")
    parser.add_argument("--hold-ms", type=int, default=1200, help="就绪后继续观察时长（毫秒）")
    parser.add_argument("--min-psram-kb", type=int, default=3072, help="PSRAM 最低可用 KB")
    parser.add_argument("--min-heap-kb", type=int, default=512, help="内部堆最低 KB")
    parser.add_argument("--bin", default=DEFAULT_BIN, help="launcher.bin 路径")
    parser.add_argument("--flash", action="store_true", help="先烧录应用分区再验证")
    parser.add_argument("--log", default="", help="将最后一次完整日志保存到文件")
    args = parser.parse_args()

    if args.flash:
        flash_app(args.port, args.flash_baud, args.bin)

    all_ok = True
    last_log = ""
    for cycle in range(1, args.cycles + 1):
        print(f"\n=== 启动验证 {cycle}/{args.cycles} ({args.port}) ===")
        log = reset_and_capture(args.port, args.baud, args.timeout, args.hold_ms)
        last_log = log
        errors = verify_log(log, args.min_psram_kb, args.min_heap_kb)
        m = re.search(r"LAUNCHER_READY\s+page=\d+\s+free_heap=(\d+)KB\s+psram=(\d+)KB", log)
        if m:
            print(f"就绪: free_heap={m.group(1)}KB psram={m.group(2)}KB")
        if errors:
            all_ok = False
            print("FAIL:")
            for e in errors:
                print("  -", e)
            print("---- 日志尾部 ----")
            print("\n".join(log.splitlines()[-40:]))
        else:
            print("PASS")

    if args.log:
        with open(args.log, "w", encoding="utf-8") as f:
            f.write(last_log)
        print(f"\n日志已保存: {args.log}")

    if all_ok:
        print(f"\n全部 {args.cycles} 次启动验证通过。")
        sys.exit(0)
    print("\n启动验证失败。")
    sys.exit(1)


if __name__ == "__main__":
    main()
