#!/usr/bin/env python3
"""Draw the launcher icon (launcher/assets/bmvr.ico): white "VR" on the orange square, as the tag next to the logo.

    python -I tools/make_launcher_icon.py --font <notosans-bold.ttf> [--out launcher/assets/bmvr.ico]

Noto Sans Bold (SIL Open Font License) is the face the launcher's tag uses: a copy is in the launcher's game-UI cache,
%LOCALAPPDATA%\\BlackMesaVR\\gameui\\ui\\themes\\default\\fonts\\notosans-bold.ttf, or get it from Google Fonts.
Each size is drawn 8x larger and scaled down, the letters centred on their ink. Needs Pillow.
"""
import argparse
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ORANGE = (0xE4, 0x71, 0x25, 255)   # Ui.BlackMesaAccent
SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]


def draw(size, font_path):
    big = size * 8
    im = Image.new("RGBA", (big, big), ORANGE)
    d = ImageDraw.Draw(im)
    # Cap height ~46 % of the square (the tag: 52 % of its height, but it is wider than tall).
    font = ImageFont.truetype(font_path, 100)
    x0, y0, x1, y1 = d.textbbox((0, 0), "VR", font=font)
    scale = big * 0.46 / (y1 - y0)
    font = ImageFont.truetype(font_path, max(1, round(100 * scale)))
    x0, y0, x1, y1 = d.textbbox((0, 0), "VR", font=font)
    d.text(((big - (x1 - x0)) / 2 - x0, (big - (y1 - y0)) / 2 - y0), "VR", font=font, fill=(255, 255, 255, 255))
    return im.resize((size, size), Image.LANCZOS)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--font", required=True)
    ap.add_argument("--out", default=str(Path(__file__).resolve().parent.parent / "launcher/assets/bmvr.ico"))
    a = ap.parse_args()
    images = [draw(s, a.font) for s in SIZES]
    images[-1].save(a.out, format="ICO", sizes=[(s, s) for s in SIZES], append_images=images[:-1])
    print(f"{a.out}: {', '.join(str(s) for s in SIZES)} px")


if __name__ == "__main__":
    main()
