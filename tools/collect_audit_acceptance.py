#!/usr/bin/env python3
"""Collect fresh native audit frames, validate the UI trace, preserve exact pixels."""
import argparse
import csv
import hashlib
import json
import re
import shutil
from pathlib import Path
import struct
import zlib
from collect_reading_acceptance import png_chunk


def save_png(path, width, height, rgb):
    rows = b"".join(b"\0" + rgb[y*width*3:(y+1)*width*3] for y in range(height))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
                     + png_chunk(b"IDAT", zlib.compress(rows, 9)) + png_chunk(b"IEND", b""))


def collect(source, output, artifact, scenes):
    output.mkdir(parents=True, exist_ok=True)
    minimum = artifact.stat().st_mtime
    trace = source / "qa-audit-fixes-state.tsv"
    assert trace.stat().st_mtime >= minimum, "stale UI trace"
    rows = list(csv.DictReader(trace.open(), delimiter="\t"))
    assert rows and rows[-1]["scene"] == "TOTAL", "acceptance has not finished"
    checks = [row for row in rows if row["scene"] != "TOTAL"]
    failures = [row for row in checks if row["pass"] != "1"]
    frames = {}
    by_scene = {}
    for path in sorted(source.glob("qa-audit-fix-*.ppm")):
        match = re.fullmatch(r"qa-audit-fix-(\d+)-(.+)-(before|after)-(top|bottom)", path.stem)
        if not match or int(match[1]) >= scenes:
            continue
        assert path.stat().st_mtime >= minimum, f"stale {path.name}"
        magic, dimensions, maximum, rgb = path.read_bytes().split(b"\n", 3)
        width, height = map(int, dimensions.split())
        assert magic == b"P6" and maximum == b"255"
        assert (width, height) == (400 if match[4] == "top" else 320, 240)
        assert len(rgb) == width * height * 3
        save_png(output / (path.stem + ".png"), width, height, rgb)
        frames[path.stem] = hashlib.sha256(rgb).hexdigest()
        if match[3] == "after":
            by_scene.setdefault(int(match[1]), {})[match[4]] = (width, height, rgb)
    assert len(frames) == scenes * 4, f"expected {scenes*4} frames, got {len(frames)}"
    # Identical fixed headers must not change when different history content
    # scrolls behind them. This caught actual text/date bleed in native frames.
    headers = [by_scene[index]["top"][2][:400*24*3] for index in (0, 3, 9)]
    header_isolated = headers[0] == headers[1] == headers[2]
    # Pixel-preserving contact sheets: two scenes, top and bottom stacked.
    for first in range(0, scenes, 2):
        width, height = 800, 484
        sheet = bytearray([230] * (width * height * 3))
        for col, scene in enumerate(range(first, min(first+2, scenes))):
            for screen, y0 in (("top", 0), ("bottom", 244)):
                w, h, rgb = by_scene[scene][screen]
                x0 = col * 400 + (400-w)//2
                for y in range(h):
                    start = ((y+y0)*width+x0)*3
                    sheet[start:start+w*3] = rgb[y*w*3:(y+1)*w*3]
        save_png(output / f"sheet-{first:02d}-{min(first+1,scenes-1):02d}.png", width, height, sheet)
    shutil.copyfile(trace, output / "native-state.tsv")
    report = {"artifact": str(artifact.resolve()), "artifact_sha256": hashlib.sha256(artifact.read_bytes()).hexdigest(),
              "scenes": scenes, "frames": len(frames), "native_resolution": True,
              "checks": len(checks), "failures": failures, "frame_hashes": frames,
              "header_isolated_from_scroll": header_isolated,
              "hardware_tested": False, "computer_use": False}
    (output / "acceptance.json").write_text(json.dumps(report, indent=2) + "\n")
    print(f"{len(frames)} fresh native frames; {len(checks)} checks; {len(failures)} failures")
    assert not failures and rows[-1]["pass"] == "0", failures
    assert header_isolated, "scrolling content leaked into the fixed header"


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("artifact", type=Path)
    parser.add_argument("--scenes", type=int, default=19)
    args = parser.parse_args()
    collect(args.source, args.output, args.artifact, args.scenes)
