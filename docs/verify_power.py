#!/usr/bin/env python3
"""低功耗相关电脑端回归验证。

覆盖：
1. 真熄屏期间自动切歌不加载音乐元数据/封面，亮屏后再补加载；
2. 仅有“满电/充电”标志但 USB 不在位时，不会在熄屏后误点亮屏幕；
3. USB 持续在位时保持插电半熄屏，不进入真熄屏（Stay On While Plugged）。

需要先构建 launcher_sim：
  cmake --build launcher/sim/build --config Release --target launcher_sim
运行：
  python docs/verify_power.py
"""

import math
import os
import struct
import subprocess
import sys
import tempfile
import time

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_EXE = os.path.join(REPO_ROOT, "launcher", "sim", "build", "Release", "launcher_sim.exe")


def write_wav(path, seconds=4, rate=8000):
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


def run_sim(exe, cwd, env_extra, run_seconds):
    env = os.environ.copy()
    env["SDL_VIDEODRIVER"] = "dummy"
    env["SDL_AUDIODRIVER"] = "dummy"
    env.update(env_extra)
    proc = subprocess.Popen(
        [exe], cwd=cwd, env=env,
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    time.sleep(run_seconds)
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=3)
    log_path = os.path.join(cwd, "launcher_sim.log")
    if not os.path.exists(log_path):
        return ""
    with open(log_path, "r", encoding="utf-8", errors="replace") as f:
        return f.read().replace("\\", "/")


def write_settings(cwd):
    with open(os.path.join(cwd, "launcher_sim_settings.ini"), "w", encoding="utf-8") as f:
        # SettingBacklightTimeout=8 -> 1s; MusicMetadata=12 -> on; KeepScreenOnCharging=13 -> on
        f.write("8=1\n12=1\n13=1\n")


def test_lazy_metadata(exe):
    tmp = tempfile.mkdtemp(prefix="esplay_lazy_")
    sd = os.path.join(tmp, "test_sd")
    os.makedirs(sd)
    write_wav(os.path.join(sd, "00_track.wav"))
    write_wav(os.path.join(sd, "01_track.wav"))
    write_settings(tmp)
    script = os.path.join(tmp, "autoplay.txt")
    events = [
        (600, "A", True), (750, "A", False),      # Home -> Files
        (1200, "A", True), (1350, "A", False),    # open track 0
        (7500, "A", True), (7900, "A", False),    # wake after track 1 auto-played off-screen
    ]
    with open(script, "w", encoding="utf-8") as f:
        for ms, key, down in events:
            f.write(f"{ms} {key} {'down' if down else 'up'}\n")
    log = run_sim(exe, tmp, {"LAUNCHER_SIM_AUTOPLAY": script}, 9.5)
    sd_fwd = sd.replace("\\", "/")
    track0 = sd_fwd + "/00_track.wav"
    track1 = sd_fwd + "/01_track.wav"
    errors = []
    if "Backlight OFF" not in log:
        errors.append("未进入真熄屏")
    if "metadata deferred (screen off): " + track1 not in log:
        errors.append("熄屏切歌时未延迟加载元数据")
    wake_pos = log.find("Backlight ON")
    req1_pos = log.find("metadata request: " + track1)
    if wake_pos < 0 or req1_pos < 0 or req1_pos < wake_pos:
        errors.append("亮屏后未重新请求当前曲目元数据")
    if "metadata request: " + track0 not in log:
        errors.append("亮屏时首曲未请求元数据")
    return errors


def test_false_full_no_wake(exe):
    tmp = tempfile.mkdtemp(prefix="esplay_power_")
    write_settings(tmp)
    log = run_sim(
        exe, tmp,
        {"LAUNCHER_SIM_BATTERY_CHARGING": "1", "LAUNCHER_SIM_BATTERY_FULL": "1",
         "LAUNCHER_SIM_BATTERY_PLUGGED": "0"},
        4.5,
    )
    errors = []
    off_pos = log.find("Backlight OFF")
    if off_pos < 0:
        errors.append("未进入真熄屏")
    elif "Backlight ON" in log[off_pos:]:
        errors.append("满电/充电标志在未插电时误唤醒了屏幕")
    return errors


def test_plugged_stays_semi_off(exe):
    tmp = tempfile.mkdtemp(prefix="esplay_power_plug_")
    write_settings(tmp)
    log = run_sim(
        exe, tmp,
        {"LAUNCHER_SIM_BATTERY_CHARGING": "0", "LAUNCHER_SIM_BATTERY_FULL": "1",
         "LAUNCHER_SIM_BATTERY_PLUGGED": "1"},
        4.5,
    )
    errors = []
    if "Backlight semi-off (10%, plugged" not in log:
        errors.append("插电在位时未进入半熄屏")
    if "Backlight OFF" in log:
        errors.append("插电在位时错误进入真熄屏")
    return errors


def main():
    exe = DEFAULT_EXE
    if len(sys.argv) > 1:
        exe = sys.argv[1]
    if not os.path.exists(exe):
        print(f"错误：找不到模拟器 {exe}，请先构建 launcher_sim")
        sys.exit(2)

    tests = [
        ("熄屏延迟加载音乐元数据", test_lazy_metadata),
        ("未插电时满电标志不误唤醒", test_false_full_no_wake),
        ("插电在位保持半熄屏", test_plugged_stays_semi_off),
    ]
    all_ok = True
    for name, fn in tests:
        errors = fn(exe)
        if errors:
            all_ok = False
            print(f"FAIL: {name}")
            for e in errors:
                print("  -", e)
        else:
            print(f"PASS: {name}")
    sys.exit(0 if all_ok else 1)


if __name__ == "__main__":
    main()
