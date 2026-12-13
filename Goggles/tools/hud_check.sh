#!/usr/bin/env bash
# Is DJI's HUD (display plane 5, gfx0) on screen? Dumps one plane-5 frame from the goggles (no effect on
# the display), pulls it, counts drawn pixels and saves a PNG.  Usage: tools/hud_check.sh [label]
#   prints: <label> hud_pixels=<n> png=<path>   n = white HUD pixels in the bottom strip; 0 = no HUD
#   Plane 5 is DJI's whole UI layer: with no drone it also holds the wallpaper; BGRA, alpha 255 there.
set -e
A="${ADB:-/d/DJI Goggles 3/platform-tools/adb.exe}"
S=987654321ABCDEF
L=${1:-hud}
OUT="$(cd "$(dirname "$0")" && pwd)/out"; mkdir -p "$OUT"; OUT="$(cygpath -m "$OUT")"  # adb and python want D:/...
export MSYS_NO_PATHCONV=1
"$A" -s $S shell "rm -f /mnt/hud.bin; echo dumpframe,vop=0,plane=5,num=1,path=/mnt/hud.bin > /proc/display/testcmd; sleep 1; ls -l /mnt/hud.bin" >/dev/null
"$A" -s $S pull /mnt/hud.bin "$OUT/$L.bin" >/dev/null
"$A" -s $S shell "rm -f /mnt/hud.bin"
python - "$OUT/$L.bin" "$OUT/$L.png" "$L" <<'EOF2'
import sys
from PIL import Image
W, H = 1920, 1080
raw = open(sys.argv[1], 'rb').read()[:W * H * 4]
im = Image.frombuffer('RGBA', (W, H), raw, 'raw', 'BGRA', 0, 1)
# DJI's HUD is white text and icons along the bottom (speed, H, D, battery, link, goggles %).
# Count near-white, opaque pixels in the bottom 140 rows: wallpaper and live video rarely get there.
strip = im.crop((0, H - 140, W, H)).getdata()
n = sum(1 for r, g, b, a in strip if a > 200 and r > 225 and g > 225 and b > 225)
bg = Image.new('RGBA', (W, H), (40, 60, 80, 255))
bg.alpha_composite(im)
bg.convert('RGB').resize((960, 540)).save(sys.argv[2])
print(f"{sys.argv[3]} hud_pixels={n} png={sys.argv[2]}")
EOF2
