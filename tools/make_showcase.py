#!/usr/bin/env python3
"""Turn the launcher's --showcase frames into the README animation (docs/DEVELOPING.md §6).

    BMVR_LAUNCHER_DATA=<test data> BMVR-Launcher.exe --showcase <frames dir>
    python -I tools/make_showcase.py <frames dir> [--out docs/images/launcher.webp] [--width 1180] [--quality 80]

Animated WebP, not GIF: full colour (a GIF's 256 colours band the blurred backgrounds and the theme fades)
at a fraction of the size. Each frame is shown for as long as it was really on screen (frames.txt: file,
ms since start), so the fades keep their speed; frames equal to the one before are merged. Needs Pillow.
"""
import argparse
from pathlib import Path

from PIL import Image, ImageChops


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("frames")
    ap.add_argument("--out", default=str(Path(__file__).resolve().parent.parent / "docs/images/launcher.webp"))
    ap.add_argument("--width", type=int, default=1180)
    ap.add_argument("--quality", type=int, default=80)
    a = ap.parse_args()

    d = Path(a.frames)
    rows = [line.split() for line in (d / "frames.txt").read_text().splitlines() if line.strip()]
    times = [int(t) for _, t in rows] + [int(rows[-1][1]) + 1500]   # the last frame holds before the loop
    frames, starts = [], []
    for i, (name, _) in enumerate(rows):
        im = Image.open(d / name).convert("RGB")
        if im.width != a.width:
            im = im.resize((a.width, round(im.height * a.width / im.width)), Image.LANCZOS)
        if frames and not ImageChops.difference(im, frames[-1]).point(lambda v: 255 if v > 6 else 0).getbbox():
            continue   # same picture as the one before: that one stays up longer
        frames.append(im)
        starts.append(times[i])
    starts.append(times[-1])
    delays = [starts[i + 1] - starts[i] for i in range(len(frames))]
    out = Path(a.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    frames[0].save(out, save_all=True, append_images=frames[1:], duration=delays, loop=0, quality=a.quality, method=6)
    print(f"{out}: {len(frames)} frames, {sum(delays) / 1000:.1f} s, {out.stat().st_size / 1e6:.1f} MB")


if __name__ == "__main__":
    main()
