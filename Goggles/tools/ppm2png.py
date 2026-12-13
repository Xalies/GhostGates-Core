"""Convert the P6 PPM frames in a folder to half-size PNGs (no dependencies), then delete the PPMs.

    python ppm2png.py <folder>
"""
import os
import struct
import sys
import zlib


def png(path, w, h, rows):
    def chunk(tag, data):
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    raw = b"".join(b"\x00" + r for r in rows)
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def convert(src, dst):
    data = open(src, "rb").read()
    parts = data.split(None, 4)  # P6 w h max pixels
    w, h = int(parts[1]), int(parts[2])
    px = parts[4][-w * h * 3:]
    hw, hh = w // 2, h // 2
    rows = []
    for y in range(hh):
        a = px[(2 * y) * w * 3:(2 * y + 1) * w * 3]
        b = px[(2 * y + 1) * w * 3:(2 * y + 2) * w * 3]
        row = bytearray(hw * 3)
        for x in range(hw):
            for c in range(3):
                i = 6 * x + c
                row[3 * x + c] = (a[i] + a[i + 3] + b[i] + b[i + 3]) // 4
        rows.append(bytes(row))
    png(dst, hw, hh, rows)


folder = sys.argv[1]
for name in sorted(os.listdir(folder)):
    if name.endswith(".ppm"):
        convert(os.path.join(folder, name), os.path.join(folder, name[:-4] + ".png"))
        os.remove(os.path.join(folder, name))
        print("png", name[:-4] + ".png")
