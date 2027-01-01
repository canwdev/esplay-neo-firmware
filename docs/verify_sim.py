#!/usr/bin/env python3
"""PC 模拟器 UI 流程自动化回归验证。

使用 `LAUNCHER_SIM_AUTOPLAY` 注入按键脚本，在无窗口（SDL dummy）环境下跑完整流程：
主页 -> 文件管理 -> 文本预览（翻页/返回）-> BMP 预览 -> 音频预览（暂停/后台）
-> 返回主页 -> 设置（切换主题、开关 SD 日志）-> Factory Reset 原地确认提示后取消
-> 返回主页 -> 再次进入文件管理。

脚本只依赖 Python 标准库；需要先构建 launcher_sim：
  cmake --build launcher/sim/build --config Release

运行：
  python docs/verify_sim.py
"""

import argparse
import math
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SIM_DIR = os.path.join(REPO_ROOT, "launcher", "sim")
DEFAULT_EXE = os.path.join(SIM_DIR, "build", "Release", "launcher_sim.exe")

# (time_ms, key, down) — times are relative to first input poll after startup.
ACTIONS = [
    # Home -> Files (focus Files tile)
    (800, "A", True), (920, "A", False),
    # Files: default focus 03_dir -> move to 00_text.txt -> open text preview
    (1800, "DOWN", True), (1920, "DOWN", False),
    (2400, "A", True), (2520, "A", False),
    # Text preview: next page, previous page, back
    (4200, "DOWN", True), (4320, "DOWN", False),
    (5000, "UP", True), (5120, "UP", False),
    (5800, "B", True), (5920, "B", False),
    # Files: move to 01_image.bmp -> open BMP preview -> back
    (7000, "DOWN", True), (7120, "DOWN", False),
    (7800, "A", True), (7920, "A", False),
    (9700, "B", True), (9820, "B", False),
    # Files: move to 02_sound.wav -> open audio preview
    (10800, "DOWN", True), (10920, "DOWN", False),
    (11500, "A", True), (11620, "A", False),
    # Audio: pause, resume, close to background
    (13600, "A", True), (13720, "A", False),
    (14300, "A", True), (14420, "A", False),
    (15100, "B", True), (15220, "B", False),
    # Back from Files root to Home (now with Music tile)
    (16200, "B", True), (16320, "B", False),
    # Home: Files -> Music -> Settings
    (17600, "RIGHT", True), (17720, "RIGHT", False),
    (18200, "RIGHT", True), (18320, "RIGHT", False),
    (19000, "A", True), (19120, "A", False),
    # Settings: Brightness -> Volume -> Metadata -> Theme, cycle themes
    (20200, "DOWN", True), (20320, "DOWN", False),
    (20800, "DOWN", True), (20920, "DOWN", False),
    (21400, "LEFT", True), (21520, "LEFT", False),
    (22000, "RIGHT", True), (22120, "RIGHT", False),
    (22600, "DOWN", True), (22720, "DOWN", False),
    (23300, "RIGHT", True), (23420, "RIGHT", False),
    (23900, "RIGHT", True), (24020, "RIGHT", False),
    (24500, "LEFT", True), (24620, "LEFT", False),
    # Theme -> Screen Off -> Stay On While Plugged -> SD Logging (toggle on/off)
    (25100, "DOWN", True), (25220, "DOWN", False),
    (25700, "DOWN", True), (25820, "DOWN", False),
    (26300, "DOWN", True), (26420, "DOWN", False),
    (26600, "RIGHT", True), (26720, "RIGHT", False),
    (26900, "LEFT", True), (27020, "LEFT", False),
    # Continue to Reboot -> Factory Reset and arm the inline confirmation
    (27200, "DOWN", True), (27320, "DOWN", False),
    (27700, "DOWN", True), (27820, "DOWN", False),
    (28700, "A", True), (28820, "A", False),
    # Leave the inline confirmation without erasing settings
    (29300, "RIGHT", True), (29420, "RIGHT", False),
    (29800, "RIGHT", True), (29920, "RIGHT", False),
    (30300, "RIGHT", True), (30420, "RIGHT", False),
    (30800, "RIGHT", True), (30920, "RIGHT", False),
    (31300, "RIGHT", True), (31420, "RIGHT", False),
    (31800, "RIGHT", True), (31920, "RIGHT", False),
    (32300, "RIGHT", True), (32420, "RIGHT", False),
    (32800, "RIGHT", True), (32920, "RIGHT", False),
    (33500, "LEFT", True), (33620, "LEFT", False),
    # Back: Factory Reset dialog -> Settings -> Home
    (34500, "B", True), (34620, "B", False),
    (35500, "B", True), (35620, "B", False),
    # Home focus is Settings (3 tiles: Files/Music/Settings) -> left twice to Files
    (36600, "LEFT", True), (36720, "LEFT", False),
    (37200, "LEFT", True), (37320, "LEFT", False),
    (37900, "A", True), (38020, "A", False),
]


def write_bmp(path, w=64, h=48):
    row_size = ((24 * w + 31) // 32) * 4
    data = bytearray()
    for y in range(h):
        for x in range(w):
            data += bytes(((x * 4) & 0xFF, (y * 5) & 0xFF, ((x + y) * 3) & 0xFF))
        data += b"\x00" * (row_size - w * 3)
    hdr = b"BM" + struct.pack("<IHHI", 14 + 40 + len(data), 0, 0, 54)
    dib = struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, len(data), 0, 0, 0, 0)
    with open(path, "wb") as f:
        f.write(hdr + dib + data)


def write_wav(path, seconds=8, rate=8000):
    n = int(seconds * rate)
    frames = bytearray()
    for i in range(n):
        v = int(2000 * math.sin(2 * math.pi * 440 * i / rate))
        frames += struct.pack("<h", v)
    data = bytes(frames)
    hdr = b"RIFF" + struct.pack("<I", 36 + len(data)) + b"WAVE"
    fmt = b"fmt " + struct.pack("<IHHIIHH", 16, 1, 1, rate, rate * 2, 2, 16)
    chunk = b"data" + struct.pack("<I", len(data))
    with open(path, "wb") as f:
        f.write(hdr + fmt + chunk + data)


def prepare_fixture(tmpdir):
    sd = os.path.join(tmpdir, "test_sd")
    os.makedirs(sd, exist_ok=True)
    # Bottom-up 24bpp BMP.
    write_bmp(os.path.join(sd, "01_image.bmp"))
    # 8 s 8 kHz mono 16-bit WAV so audio preview stays alive through pause/resume.
    write_wav(os.path.join(sd, "02_sound.wav"))
    # Text spanning multiple pages.
    with open(os.path.join(sd, "00_text.txt"), "w", encoding="utf-8") as f:
        for i in range(260):
            f.write(f"Line {i:03d}: The quick brown fox jumps over the lazy dog.\n")
    os.makedirs(os.path.join(sd, "03_dir"), exist_ok=True)
    with open(os.path.join(sd, "03_dir", "inner.txt"), "w", encoding="utf-8") as f:
        f.write("inner file\n")

    script = os.path.join(tmpdir, "autoplay.txt")
    with open(script, "w", encoding="utf-8") as f:
        for ms, key, down in ACTIONS:
            f.write(f"{ms} {key} {'down' if down else 'up'}\n")
    return script


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--exe", default=DEFAULT_EXE)
    parser.add_argument("--keep", action="store_true", help="保留临时目录")
    args = parser.parse_args()

    if not os.path.exists(args.exe):
        print(f"错误：找不到模拟器 {args.exe}，请先构建 launcher_sim")
        sys.exit(2)

    tmpdir = tempfile.mkdtemp(prefix="esplay_sim_verify_")
    try:
        script = prepare_fixture(tmpdir)
        env = os.environ.copy()
        env["SDL_VIDEODRIVER"] = "dummy"
        env["SDL_AUDIODRIVER"] = "dummy"
        env["LAUNCHER_SIM_AUTOPLAY"] = script
        log_path = os.path.join(tmpdir, "launcher_sim.log")

        proc = subprocess.Popen(
            [args.exe], cwd=tmpdir, env=env,
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        last_ms = ACTIONS[-1][0]
        deadline = time.time() + last_ms / 1000.0 + 2.5
        early_exit = None
        while time.time() < deadline:
            if proc.poll() is not None:
                early_exit = proc.returncode
                break
            time.sleep(0.2)
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=3)

        log = ""
        if os.path.exists(log_path):
            with open(log_path, "r", encoding="utf-8", errors="replace") as f:
                log = f.read()

        errors = []
        if early_exit is not None:
            errors.append(f"模拟器提前退出，exit={early_exit}")
        if "SD logging enabled" not in log:
            errors.append("SD logging setting did not enable")
        if "SD logging disabled" not in log:
            errors.append("SD logging setting did not disable")

        def count(s):
            return log.count(s)

        checks = {
            "进入文件管理": ("I/ui_home: enter Files", 1),
            "文本预览打开": ("Opening text preview:", 1),
            "文本索引/翻页": ("indexed ", 1),
            "BMP 预览打开": ("Opening bmp preview:", 1),
            "音频预览/起播": ("start_track: ", 1),
            "进入设置": ("I/ui_home: enter Settings", 1),
            "返回主页后再次进入文件管理": ("I/ui_home: enter Files", 2),
        }
        for name, (marker, min_count) in checks.items():
            if count(marker) < min_count:
                errors.append(f"缺少标记 [{name}] `{marker}` (出现 {count(marker)} 次，期望 >= {min_count})")

        for bad in ("Guru Meditation", "Unhandled exception", "Segmentation fault", "assert failed"):
            if bad in log:
                errors.append(f"日志出现异常: {bad}")

        if errors:
            print("模拟器自动化验证 FAIL:")
            for e in errors:
                print("  -", e)
            print("\n---- 日志尾部 60 行 ----")
            print("\n".join(log.splitlines()[-60:]))
            sys.exit(1)

        print("模拟器自动化验证 PASS")
        print(f"关键标记: enterFiles={count('I/ui_home: enter Files')}, "
              f"textOpen={count('Opening text preview:')}, "
              f"bmpOpen={count('Opening bmp preview:')}, "
              f"audioStart={count('start_track: ')}, "
              f"enterSettings={count('I/ui_home: enter Settings')}, "
              f"fmCreate={count('fm_create')}")
    finally:
        if args.keep:
            print(f"临时目录保留: {tmpdir}")
        else:
            shutil.rmtree(tmpdir, ignore_errors=True)


if __name__ == "__main__":
    main()
