#!/usr/bin/env python3
"""从 PC 模拟器自动生成音乐播放器截图（可选合成到文档截图中）。

示例：
  python docs/screenshot_sim.py \
      --track "path/to/song.mp3" \
      --out out.png

  # 抓取截图并替换现有合成图中的指定区域（区域为最终图片像素坐标）
  python docs/screenshot_sim.py \
      --track "path/to/song.mp3" \
      --out /tmp/music_player.png \
      --compose docs/screenshots.png \
      --compose-out docs/screenshots_new.png \
      --region 1390,2271,1280,960 \
      --scale 4

依赖：仅 Python 标准库，以及已构建的模拟器
`launcher/sim/build/Release/launcher_sim.exe`。
模拟器通过环境变量 `LAUNCHER_SIM_SCREENSHOT` 输出 320x240 BMP。
"""

import argparse
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zlib

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_EXE = os.path.join(REPO_ROOT, "launcher", "sim", "build", "Release",
                           "launcher_sim.exe")


# ----------------------------------------------------------------- BMP / PNG

def bmp_to_rgb(path):
    data = open(path, "rb").read()
    if len(data) < 54 or data[:2] != b"BM":
        raise ValueError("invalid BMP: " + path)
    offset = struct.unpack_from("<I", data, 10)[0]
    w, h = struct.unpack_from("<ii", data, 18)
    bpp = struct.unpack_from("<H", data, 28)[0]
    if bpp != 24:
        raise ValueError("only 24-bit BMP is supported")
    flip = h > 0
    h = abs(h)
    stride = (w * 3 + 3) & ~3
    rows = []
    for y in range(h):
        src_y = (h - 1 - y) if flip else y
        start = offset + src_y * stride
        row = data[start:start + w * 3]
        rgb = bytearray(w * 3)
        for x in range(w):
            b, g, r = row[x * 3:x * 3 + 3]
            rgb[x * 3 + 0] = r
            rgb[x * 3 + 1] = g
            rgb[x * 3 + 2] = b
        rows.append(bytes(rgb))
    return w, h, b"".join(rows)


def png_chunk(tag, payload):
    return (struct.pack(">I", len(payload)) + tag + payload +
            struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF))


def write_png(path, w, h, channels, rows):
    """rows: list of bytes per scanline (RGB or RGBA)."""
    raw = bytearray()
    for row in rows:
        raw.append(0)
        raw.extend(row)
    ctype = 2 if channels == 3 else 6
    png = b"\x89PNG\r\n\x1a\n"
    png += png_chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, ctype, 0, 0, 0))
    png += png_chunk(b"IDAT", zlib.compress(bytes(raw), 6))
    png += png_chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)


def write_screenshot_png(bmp_path, png_path):
    w, h, rgb = bmp_to_rgb(bmp_path)
    rows = [rgb[y * w * 3:(y + 1) * w * 3] for y in range(h)]
    write_png(png_path, w, h, 3, rows)


def read_png(path):
    data = open(path, "rb").read()
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG: " + path)
    pos = 8
    idat = bytearray()
    w = h = bpp = ctype = None
    while pos < len(data):
        ln = struct.unpack(">I", data[pos:pos + 4])[0]
        typ = data[pos + 4:pos + 8]
        chunk = data[pos + 8:pos + 8 + ln]
        pos += 12 + ln
        if typ == b"IHDR":
            w, h, bd, ctype, _comp, _filt, interlace = struct.unpack(
                ">IIBBBBB", chunk)
            if bd != 8 or interlace != 0:
                raise ValueError("unsupported PNG format")
            bpp = {2: 3, 6: 4}.get(ctype)
            if bpp is None:
                raise ValueError("unsupported PNG color type %d" % ctype)
        elif typ == b"IDAT":
            idat.extend(chunk)
        elif typ == b"IEND":
            break
    raw = zlib.decompress(bytes(idat))
    stride = w * bpp
    rows = []
    prev = bytearray(stride)
    p = 0
    for _y in range(h):
        ft = raw[p]
        p += 1
        row = bytearray(raw[p:p + stride])
        p += stride
        if ft == 1:
            for i in range(bpp, stride):
                row[i] = (row[i] + row[i - bpp]) & 255
        elif ft == 2:
            for i in range(stride):
                row[i] = (row[i] + prev[i]) & 255
        elif ft == 3:
            for i in range(stride):
                a = row[i - bpp] if i >= bpp else 0
                row[i] = (row[i] + ((a + prev[i]) >> 1)) & 255
        elif ft == 4:
            for i in range(stride):
                a = row[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                pa = abs(b - c)
                pb = abs(a - c)
                pc = abs(a + b - 2 * c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                row[i] = (row[i] + pr) & 255
        elif ft != 0:
            raise ValueError("unsupported PNG filter %d" % ft)
        rows.append(row)
        prev = row
    return w, h, bpp, rows


def composite_panel(base_path, shot_path, out_path, region, scale):
    bx, by, bw, bh = region
    sw, sh, _rgb = bmp_to_rgb(shot_path)
    out_w = sw * scale
    out_h = sh * scale
    if out_w != bw or out_h != bh:
        raise ValueError(
            "region %dx%d does not match screenshot %dx%d * scale %d" %
            (bw, bh, sw, sh, scale))

    w, h, bpp, rows = read_png(base_path)
    if bx < 0 or by < 0 or bx + bw > w or by + bh > h:
        raise ValueError("region outside base image")

    # Build scaled screenshot scanlines once.
    scaled = []
    for sy in range(sh):
        src = _rgb[sy * sw * 3:(sy + 1) * sw * 3]
        line = bytearray(bw * bpp)
        if bpp == 3:
            for sx in range(sw):
                line[sx * scale * 3:(sx + 1) * scale * 3] = src[sx * 3:sx * 3 + 3] * scale
        else:
            for sx in range(sw):
                px = src[sx * 3:sx * 3 + 3] + b"\xff"
                line[sx * scale * 4:(sx + 1) * scale * 4] = px * scale
        scaled.append(bytes(line))

    for dy in range(bh):
        line = scaled[dy // scale]
        row = rows[by + dy]
        row[bx * bpp:(bx + bw) * bpp] = line

    write_png(out_path, w, h, bpp, rows)


# ------------------------------------------------------------------ simulator

def write_wav(path, seconds=12, rate=8000):
    import math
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


def run_sim_screenshot(exe, track, out_bmp, delay_ms, theme, timeout_s):
    out_bmp = os.path.abspath(out_bmp)
    tmpdir = tempfile.mkdtemp(prefix="esplay_shot_")
    sd = os.path.join(tmpdir, "test_sd")
    os.makedirs(os.path.join(sd, "00_dir"), exist_ok=True)
    with open(os.path.join(sd, "00_dir", "inner.txt"), "w", encoding="utf-8") as f:
        f.write("x\n")

    if track:
        track_abs = os.path.abspath(track)
        if not os.path.exists(track_abs):
            raise FileNotFoundError(track_abs)
        base = os.path.basename(track_abs)
        shutil.copy2(track_abs, os.path.join(sd, base))
        stem = os.path.splitext(base)[0]
        for ext in (".jpg", ".jpeg", ".png"):
            side = os.path.splitext(track_abs)[0] + ext
            if os.path.exists(side):
                shutil.copy2(side, os.path.join(sd, stem + ext))
    else:
        write_wav(os.path.join(sd, "01_sound.wav"))

    if theme is not None:
        with open(os.path.join(tmpdir, "launcher_sim_settings.ini"), "w",
                  encoding="utf-8") as f:
            f.write("7=%d\n" % theme)

    script_path = os.path.join(tmpdir, "autoplay.txt")
    actions = [
        (600, "A"),
        (1400, "DOWN"),
        (2000, "A"),
    ]
    with open(script_path, "w", encoding="utf-8") as f:
        for ms, key in actions:
            f.write(f"{ms} {key} down\n{ms + 100} {key} up\n")

    env = os.environ.copy()
    env["SDL_VIDEODRIVER"] = "dummy"
    env["SDL_AUDIODRIVER"] = "dummy"
    env["LAUNCHER_SIM_AUTOPLAY"] = script_path
    env["LAUNCHER_SIM_SCREENSHOT"] = out_bmp
    env["LAUNCHER_SIM_SCREENSHOT_MS"] = str(delay_ms)

    if os.path.exists(out_bmp):
        os.remove(out_bmp)

    log_path = os.path.join(tmpdir, "launcher_sim.log")
    proc = subprocess.Popen(
        [exe], cwd=tmpdir, env=env,
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    deadline = time.time() + max(timeout_s, delay_ms / 1000.0 + 6.0)
    ok = False
    try:
        while time.time() < deadline:
            if os.path.exists(out_bmp) and os.path.getsize(out_bmp) > 54:
                ok = True
                break
            if proc.poll() is not None:
                break
            time.sleep(0.1)
        time.sleep(0.15)
    finally:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=3)

    if not ok:
        log = ""
        if os.path.exists(log_path):
            log = open(log_path, "rb").read().decode("utf-8", "replace")
        shutil.rmtree(tmpdir, ignore_errors=True)
        raise RuntimeError("simulator did not produce screenshot\n" + log[-4000:])

    shutil.rmtree(tmpdir, ignore_errors=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--track", default=None,
                        help="audio file to play in the screenshot")
    parser.add_argument("--out", required=True,
                        help="output 320x240 screenshot PNG (written even when composing)")
    parser.add_argument("--exe", default=DEFAULT_EXE,
                        help="launcher_sim executable path")
    parser.add_argument("--delay-ms", type=int, default=5000,
                        help="screenshot delay from simulator start (default 5000)")
    parser.add_argument("--theme", type=int, default=1,
                        help="theme index written to settings (default 1 = Green Light); -1 keeps default")
    parser.add_argument("--timeout-s", type=float, default=20.0)
    parser.add_argument("--compose", default=None,
                        help="base PNG to composite the screenshot into")
    parser.add_argument("--compose-out", default=None,
                        help="output path for composed PNG")
    parser.add_argument("--region", default=None,
                        help="x,y,w,h in base PNG to replace (default 1390,2271,1280,960)")
    parser.add_argument("--scale", type=int, default=4,
                        help="nearest-neighbor scale for composed screenshot (default 4)")
    args = parser.parse_args()

    if not os.path.exists(args.exe):
        print("error: simulator not found: " + args.exe, file=sys.stderr)
        return 2

    tmp_bmp = args.out + ".sim.bmp"
    shot_png = args.out

    theme = None if args.theme < 0 else args.theme
    run_sim_screenshot(args.exe, args.track, tmp_bmp, args.delay_ms, theme,
                       args.timeout_s)
    write_screenshot_png(tmp_bmp, shot_png)

    if args.compose:
        if not args.compose_out:
            print("error: --compose-out is required with --compose", file=sys.stderr)
            return 2
        region = tuple(int(v) for v in (args.region or "1390,2271,1280,960").split(","))
        if len(region) != 4:
            print("error: --region must be x,y,w,h", file=sys.stderr)
            return 2
        composite_panel(args.compose, tmp_bmp, args.compose_out, region, args.scale)

    try:
        os.remove(tmp_bmp)
    except OSError:
        pass
    print("saved", args.compose_out if args.compose else args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
