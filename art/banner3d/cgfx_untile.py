"""Undo the 3DS texture tiling for an RGBA4 image.

Textures are stored as 8x8 tiles whose pixels follow a Morton (Z) order, and
pycgfx feeds the swizzler a vertically flipped image, so the last tile row is
the top of the picture. Both facts are undone here.
"""
import numpy as np

_MORTON = None


def morton_order():
    global _MORTON
    if _MORTON is None:
        order = []
        for i in range(64):
            x = (i & 1) | ((i >> 1) & 2) | ((i >> 2) & 4)
            y = ((i >> 1) & 1) | ((i >> 2) & 2) | ((i >> 3) & 4)
            order.append((x, y))
        _MORTON = order
    return _MORTON


def untile_rgba4(data: bytes, width: int, height: int) -> np.ndarray:
    out = np.zeros((height, width, 4), dtype=np.uint8)
    raw = np.frombuffer(data, dtype='<u2')
    order = morton_order()
    at = 0
    for ty in range(0, height, 8):
        for tx in range(0, width, 8):
            for x, y in order:
                px = raw[at]
                at += 1
                a = (px & 0xf) * 17
                b = ((px >> 4) & 0xf) * 17
                g = ((px >> 8) & 0xf) * 17
                r = ((px >> 12) & 0xf) * 17
                out[ty + y, tx + x] = (r, g, b, a)
    return out[::-1]
