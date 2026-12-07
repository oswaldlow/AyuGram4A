#!/usr/bin/env python3
"""Fail a 3DS build when the bundled BCFNT loses required input glyphs."""

from __future__ import annotations

import argparse
import re
import struct
from pathlib import Path


EMOJI_FIRST = 0x1F000
EMOJI_ALIAS_FIRST = 0xE000
REQUIRED_FALLBACK = ord("?")
# These are not decorative samples: they cover the characters exposed by the
# native EN/TR/RU composer, including the Turkish lower/upper pair whose
# absence would turn a working keyboard into silent missing-glyph input.
REQUIRED_TEXT_GLYPHS = (
    ord(" "), ord("q"), ord("x"), ord("z"), ord("I"),
    0x00C7, 0x00E7,  # Ç ç
    0x00D6, 0x00F6,  # Ö ö
    0x00DC, 0x00FC,  # Ü ü
    0x011E, 0x011F,  # Ğ ğ
    0x0131,          # ı (uppercase is ASCII I)
    0x015E, 0x015F,  # Ş ş
    0x0419, 0x0439,  # Й й
    0x042F, 0x044F,  # Я я
)
CMAP_HEADER_SIZE = 20


def read_u16(data: bytes, offset: int) -> int:
    if offset + 2 > len(data):
        raise ValueError("truncated BCFNT cmap")
    return struct.unpack_from("<H", data, offset)[0]


def cmap_contains(data: bytes, section: int, codepoint: int) -> bool:
    size, first, last, method, _reserved, _next = struct.unpack_from(
        "<IHHHHI", data, section + 4
    )
    if size < CMAP_HEADER_SIZE or section + size > len(data):
        return False
    if not first <= codepoint <= last:
        return False

    body = section + CMAP_HEADER_SIZE
    if method == 0:  # direct mapping
        return body + 2 <= section + size
    if method == 1:  # table mapping; 0xffff means no glyph
        index = body + (codepoint - first) * 2
        return read_u16(data, index) != 0xFFFF
    if method == 2:  # scan mapping: u16 count, then {code, glyph} pairs
        count = read_u16(data, body)
        for index in range(count):
            entry = body + 2 + index * 4
            if entry + 4 > section + size:
                return False
            if read_u16(data, entry) == codepoint:
                return True
    return False


def support_array(header: Path, name: str) -> tuple[int, ...]:
    text = header.read_text(encoding="utf-8")
    match = re.search(
        rf"constexpr std::uint32_t {name}\[\] = \{{(?P<body>.*?)\n\}};",
        text,
        re.DOTALL,
    )
    if match is None:
        raise SystemExit(f"Generated emoji support table has no {name} array")
    entries = tuple(
        int(codepoint, 16)
        for codepoint in re.findall(r"^\s*0x([0-9A-F]+)U,$", match.group("body"), re.MULTILINE)
    )
    if not entries:
        raise SystemExit(f"Generated emoji support table has an empty {name} array")
    if tuple(sorted(entries)) != entries or len(set(entries)) != len(entries):
        raise SystemExit(f"Generated emoji support table has invalid {name} entries")
    return entries


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("font", type=Path)
    parser.add_argument("support", type=Path)
    args = parser.parse_args()

    data = args.font.read_bytes()
    if data[:4] != b"CFNT":
        raise SystemExit(f"{args.font}: not a BCFNT font")

    cmaps: list[int] = []
    offset = 0
    while True:
        offset = data.find(b"CMAP", offset)
        if offset < 0:
            break
        if offset + CMAP_HEADER_SIZE <= len(data):
            cmaps.append(offset)
        offset += 4

    modern_sources = support_array(args.support, "kModernEmojiCodepoints")
    legacy_sources = support_array(args.support, "kLegacyEmojiCodepoints")
    modern_aliases = tuple(
        EMOJI_ALIAS_FIRST + source - EMOJI_FIRST
        for source in modern_sources
    )
    required_glyphs = modern_aliases + legacy_sources + (REQUIRED_FALLBACK,)
    missing = [
        f"U+{codepoint:04X}"
        for codepoint in required_glyphs
        if not any(cmap_contains(data, section, codepoint) for section in cmaps)
    ]
    if missing:
        raise SystemExit(
            "BCFNT emoji glyphs missing: " + ", ".join(missing)
        )
    missing_text = [
        f"U+{codepoint:04X}"
        for codepoint in REQUIRED_TEXT_GLYPHS
        if not any(cmap_contains(data, section, codepoint) for section in cmaps)
    ]
    if missing_text:
        raise SystemExit(
            "BCFNT input glyphs missing: " + ", ".join(missing_text)
        )
    print(
        f"Verified {len(required_glyphs)} emoji/fallback glyphs in "
        f"{args.font.name}: {len(modern_aliases)} modern aliases, "
        f"{len(legacy_sources)} BMP emoji, {len(REQUIRED_TEXT_GLYPHS)} "
        f"input glyphs ({len(cmaps)} CMAP sections)."
    )


if __name__ == "__main__":
    main()
