#!/usr/bin/env python3
"""Emit the compact Noto Sans subset used by the native 3DS interface."""

from __future__ import annotations


RANGES = (
    (0x0020, 0x02AF),  # Latin, Turkish and Latin Extended
    (0x0300, 0x036F),  # Combining marks
    (0x0370, 0x052F),  # Greek, Cyrillic and Cyrillic Supplement
    (0x2000, 0x206F),  # General punctuation
    (0x20A0, 0x20CF),  # Currency symbols
    (0x2100, 0x214F),  # Letterlike symbols
    (0x2190, 0x21FF),  # Arrows
    (0x2500, 0x257F),  # Box drawing
    (0x25A0, 0x25FF),  # Geometric symbols
    (0x2600, 0x27BF),  # Common monochrome symbols
    (0xFE00, 0xFE0F),  # Emoji text/presentation selectors
    (0xE000, 0xEAFF),  # BMP aliases for modern U+1F emoji
)

# Emoji that predate the U+1F plane are already valid u16 BCFNT codepoints.
# Keep this aligned with tools/remap_emoji_font.py's candidate regions.
LEGACY_EMOJI_RANGES = (
    (0x2194, 0x2199),
    (0x21A9, 0x21AA),
    (0x231A, 0x231B),
    (0x23E9, 0x23F3),
    (0x23F8, 0x23FA),
    (0x2934, 0x2935),
    (0x2B05, 0x2B07),
    (0x2B1B, 0x2B1C),
)
LEGACY_EMOJI_SINGLETONS = (
    0x00A9, 0x00AE, 0x203C, 0x2049, 0x20E3, 0x2122, 0x2139,
    0x2328, 0x23CF, 0x3030, 0x303D, 0x3297, 0x3299,
    0x2B50, 0x2B55,
)


def main() -> None:
    codepoint_set = {
        codepoint
        for first, last in RANGES + LEGACY_EMOJI_RANGES
        for codepoint in range(first, last + 1)
    }
    codepoint_set.update(LEGACY_EMOJI_SINGLETONS)
    codepoints = [f"0x{codepoint:04X}" for codepoint in sorted(codepoint_set)]
    for start in range(0, len(codepoints), 24):
        print(" ".join(codepoints[start : start + 24]))


if __name__ == "__main__":
    main()
