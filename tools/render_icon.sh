#!/bin/bash
# render_icon.sh: docs/icon/icon.svg -> docs/icon/icon_1024.png (macOS, Linux, the AppImage: with its 100 px margin),
# icon.ico (the exe, 16 to 256 px: the rounded square alone, no margin), icon.icns (macOS) and the Android launcher
# icons (48 to 192 px, with the margin). Needs rsvg-convert (MSYS2: mingw-w64-ucrt-x86_64-librsvg) and tools/venv's
# Pillow. Run from anywhere.
set -e
R="$(cd "$(dirname "$0")/.." && pwd)"
cd "$R"
export PATH="/c/msys64/ucrt64/bin:$PATH"
T="$(mktemp -d)"
rsvg-convert -w 1024 -h 1024 docs/icon/icon.svg -o docs/icon/icon_1024.png
rsvg-convert -w 2048 -h 2048 docs/icon/icon.svg -o "$T/icon_2048.png"
PY=tools/venv/Scripts/python.exe
[ -x "$PY" ] || PY=tools/venv/bin/python
"$PY" -I - "$T/icon_2048.png" <<'EOF'
import sys
from PIL import Image
big = Image.open(sys.argv[1]).convert('RGBA')
full = Image.open('docs/icon/icon_1024.png').convert('RGBA')
square = big.crop((200, 200, 1848, 1848))  # (the rounded square: 100 .. 924 of 1024)
sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
imgs = [square.resize((s, s), Image.LANCZOS) for s in sizes]
imgs[-1].save('docs/icon/icon.ico', sizes=[(s, s) for s in sizes], append_images=imgs[:-1])
full.save('docs/icon/icon.icns')
for d, s in (('mdpi', 48), ('hdpi', 72), ('xhdpi', 96), ('xxhdpi', 144), ('xxxhdpi', 192)):
    big.resize((s, s), Image.LANCZOS).save('android/app/src/main/res/mipmap-%s/ic_launcher.png' % d, optimize=True)
print('icon: docs/icon/icon_1024.png, icon.ico, icon.icns, android mipmaps')
EOF
rm -rf "$T"
