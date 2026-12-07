#!/usr/bin/env python3
"""Collect native emulator framebuffers from the isolated reading/zoom fixture."""

import argparse
import json
from pathlib import Path
import struct
import zlib


def png_chunk(kind, data):
    return (struct.pack(">I", len(data)) + kind + data
            + struct.pack(">I", zlib.crc32(kind + data) & 0xffffffff))


def collect(source, output, artifact):
    output.mkdir(parents=True, exist_ok=True)
    frames = {}
    for label in ("reading", "photo-fit", "photo-zoom", "photo-reset"):
        for screen, expected_width in (("top", 400), ("bottom", 320)):
            name = f"qa-{label}-{screen}"
            path = source / f"{name}.ppm"
            assert path.stat().st_mtime >= artifact.stat().st_mtime, f"stale {name}"
            magic, dimensions, maximum, rgb = path.read_bytes().split(b"\n", 3)
            w, h = map(int, dimensions.split())
            assert magic == b"P6" and maximum == b"255"
            assert (w, h) == (expected_width, 240) and len(rgb) == w * h * 3
            raw = b"".join(b"\0" + rgb[y*w*3:(y+1)*w*3] for y in range(h))
            png = (b"\x89PNG\r\n\x1a\n"
                   + png_chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
                   + png_chunk(b"IDAT", zlib.compress(raw, 9)) + png_chunk(b"IEND", b""))
            (output / f"{name}.png").write_bytes(png)
            frames[name] = (w, h, rgb)

    def pixel(name, x, y):
        w, _, data = frames[name]
        return tuple(data[(y*w+x)*3:(y*w+x)*3+3])

    fit = "qa-photo-fit-top"
    zoom = "qa-photo-zoom-top"
    assert pixel(fit, 100, 65) == (230, 45, 55)
    assert pixel(fit, 300, 65) == (35, 180, 75)
    assert pixel(fit, 100, 190) == (45, 80, 230)
    assert pixel(fit, 300, 190) == (240, 205, 35)
    assert pixel(zoom, 20, 100) == (45, 80, 230)
    assert pixel(zoom, 200, 100) == (240, 205, 35)
    assert frames[fit] == frames["qa-photo-reset-top"]
    report = {"frames": list(frames), "native_resolution": True,
              "photo_uv_quadrants": True, "zoom_pan_crop": True,
              "fit_reset_pixel_equal": True, "hardware_input_tested": False}
    (output / "acceptance.json").write_text(json.dumps(report, indent=2) + "\n")
    print("PASS: eight native frames, photo UVs, zoom/pan crop, pixel-identical fit reset")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("artifact", type=Path)
    args = parser.parse_args()
    collect(args.source, args.output, args.artifact)
