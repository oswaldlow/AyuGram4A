#!/usr/bin/env python3
"""Convert the preview's BMP frames to PNG and print a one-line check of each.

The check is what someone without eyes on the image needs: distinct colours
(a blank or single-colour frame is a failed render) and how much of the frame
differs from the background.
"""
import os
import sys

from PIL import Image


def main(directory: str) -> int:
    bad = 0
    names = sorted(n for n in os.listdir(directory) if n.endswith(".bmp"))
    for name in names:
        src = os.path.join(directory, name)
        dst = src[:-4] + ".png"
        img = Image.open(src).convert("RGB")
        img.save(dst, optimize=False, compress_level=6)
        os.remove(src)
        colours = img.getcolors(maxcolors=1 << 20)
        distinct = len(colours) if colours else (1 << 20)
        background = max(colours)[0] if colours else 0
        busy = 100.0 * (1.0 - background / (img.width * img.height))
        flag = "" if distinct > 64 else "   <-- suspicious: almost uniform"
        if flag:
            bad += 1
        print(f"  {dst}  {img.width}x{img.height}  {distinct} colours  "
              f"{busy:.1f}% non-background{flag}")
    if not names:
        print("  no frames rendered")
        return 1
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1] if len(sys.argv) > 1 else "."))
