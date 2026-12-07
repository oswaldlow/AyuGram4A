#!/usr/bin/env python3
"""Reject a stale, truncated, or reordered ordinary-emoji atlas."""

from __future__ import annotations

import argparse
import hashlib
import re
from pathlib import Path


EXPECTED_SIZE = 512 * 512 * 4


def codepoints(header_path: Path) -> list[int]:
    header = header_path.read_text(encoding="utf-8")
    result: list[int] = []
    for name in ("Modern", "Legacy"):
        match = re.search(
            rf"k{name}EmojiCodepoints\[\]\s*=\s*\{{(.*?)\}};",
            header,
            re.S,
        )
        if match is None:
            raise ValueError(f"missing {name} emoji table")
        result.extend(
            int(value, 16)
            for value in re.findall(r"0x([0-9A-Fa-f]+)U", match.group(1))
        )
    return result


def sequences(header_path: Path) -> list[tuple[tuple[int, ...], int]]:
    header = header_path.read_text(encoding="utf-8")
    table = re.search(
        r"kColorEmojiSequences\[\]\s*=\s*\{(.*?)\};", header, re.S
    )
    if table is None:
        raise ValueError("missing colour emoji sequence table")

    result: list[tuple[tuple[int, ...], int]] = []
    for values, length_text, index_text in re.findall(
        r"\{\{([^}]*)\},\s*(\d+)U,\s*(\d+)U\}", table.group(1)
    ):
        padded = tuple(
            int(value, 16)
            for value in re.findall(r"0x([0-9A-Fa-f]+)U", values)
        )
        length = int(length_text)
        if length < 2 or length > len(padded):
            raise ValueError("invalid colour emoji sequence length")
        if any(padded[length:]):
            raise ValueError("non-zero padding in colour emoji sequence")
        result.append((padded[:length], int(index_text)))

    if not result:
        raise ValueError("empty colour emoji sequence table")
    keys = [entry for entry, _ in result]
    if len(set(keys)) != len(keys):
        raise ValueError("duplicate colour emoji sequence")
    if keys != sorted(keys, key=lambda entry: (entry[0], -len(entry), entry)):
        raise ValueError("colour emoji sequences are not in matcher order")
    return result


def mapping_payload(entries: list[tuple[int, ...]]) -> bytes:
    return b"".join(
        len(entry).to_bytes(1, "little")
        + b"".join(codepoint.to_bytes(4, "little") for codepoint in entry)
        for entry in entries
    )


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("manifest", type=Path)
    parser.add_argument("header", type=Path)
    parser.add_argument("sequence_header", type=Path)
    parser.add_argument("pages", nargs=2, type=Path)
    args = parser.parse_args()

    metadata = {}
    for line in args.manifest.read_text(encoding="utf-8").splitlines():
        key, separator, value = line.partition("=")
        if not separator or key in metadata:
            raise ValueError("malformed colour emoji atlas manifest")
        metadata[key] = value

    supported = codepoints(args.header)
    sequence_entries = sequences(args.sequence_header)
    expected_indices = list(
        range(len(supported), len(supported) + len(sequence_entries))
    )
    if [index for _, index in sequence_entries] != expected_indices:
        raise ValueError("colour emoji sequence atlas indices are not contiguous")
    mappings = [(value,) for value in supported]
    mappings.extend(entry for entry, _ in sequence_entries)
    expected = {
        "format": "tg3ds-color-emoji-atlas-v2",
        "atlas_size": "512",
        "tile_size": "24",
        "entries_per_page": str(21 * 21),
        "single_count": str(len(supported)),
        "sequence_count": str(len(sequence_entries)),
        "entry_count": str(len(mappings)),
        "mapping_sha256": hashlib.sha256(mapping_payload(mappings)).hexdigest(),
    }
    for key, value in expected.items():
        if metadata.get(key) != value:
            raise ValueError(f"atlas manifest mismatch for {key}")

    for index, page in enumerate(args.pages):
        payload = page.read_bytes()
        if len(payload) != EXPECTED_SIZE:
            raise ValueError(f"atlas page {index} has {len(payload)} bytes")
        digest = hashlib.sha256(payload).hexdigest()
        if metadata.get(f"page_{index}_sha256") != digest:
            raise ValueError(f"atlas page {index} digest mismatch")

    print(
        f"Verified {len(supported)} single colour emoji and "
        f"{len(sequence_entries)} sequences across 2 atlas pages."
    )


if __name__ == "__main__":
    main()
