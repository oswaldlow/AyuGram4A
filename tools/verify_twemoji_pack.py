#!/usr/bin/env python3
"""Reject a stale, malformed, or incorrectly attributed Twemoji pack."""

from __future__ import annotations

import argparse
import hashlib
import re
import struct
from pathlib import Path


MAGIC = b"TG3EMJ1\0"
VERSION = 1
HEADER_SIZE = 32
MAX_COMPONENTS = 9
ENTRY_SIZE = 48
EXPECTED_COUNT = 4009
EXPECTED_SOURCE_BYTES = 4_248_486
EXPECTED_TREE_SHA256 = (
    "ce369bfc2a998d0831f2e4193e190f5fdf56299a7ecd77f16536a2989b80ec0c"
)
UPSTREAM_REVISION = "388f518b756404152f128a3539f5e7f9a6f1ebd6"
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"


def manifest_values(path: Path) -> dict[str, str]:
    result: dict[str, str] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        key, separator, value = line.partition("=")
        if not separator or key in result:
            raise ValueError("malformed Twemoji manifest")
        result[key] = value
    return result


def mapping_payload(keys: list[tuple[int, ...]]) -> bytes:
    return b"".join(
        bytes((len(key),))
        + b"".join(codepoint.to_bytes(4, "little") for codepoint in key)
        for key in keys
    )


def catalog_codepoints(path: Path) -> list[int]:
    header = path.read_text(encoding="utf-8")
    table = re.search(
        r"kTwemojiSingleCodepoints\[\]\s*=\s*\{(.*?)\};", header, re.S
    )
    if table is None:
        raise ValueError("missing generated Twemoji catalog")
    return [
        int(value, 16)
        for value in re.findall(r"0x([0-9A-Fa-f]+)U", table.group(1))
    ]


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("manifest", type=Path)
    parser.add_argument("catalog_header", type=Path)
    parser.add_argument("pack", type=Path)
    args = parser.parse_args()

    metadata = manifest_values(args.manifest)
    packed = args.pack.read_bytes()
    if len(packed) < HEADER_SIZE:
        raise ValueError("Twemoji pack is truncated")
    magic, version, count, max_components, entry_size, data_offset, reserved = (
        struct.unpack("<8s6I", packed[:HEADER_SIZE])
    )
    if (
        magic != MAGIC
        or version != VERSION
        or count != EXPECTED_COUNT
        or max_components != MAX_COMPONENTS
        or entry_size != ENTRY_SIZE
        or data_offset != HEADER_SIZE + count * ENTRY_SIZE
        or reserved != 0
        or data_offset > len(packed)
    ):
        raise ValueError("Twemoji pack header mismatch")

    keys: list[tuple[int, ...]] = []
    png_offset = data_offset
    png_payloads = bytearray()
    for index in range(count):
        offset = HEADER_SIZE + index * ENTRY_SIZE
        values = struct.unpack("<9IB3xII", packed[offset : offset + ENTRY_SIZE])
        padded = values[:MAX_COMPONENTS]
        length, stored_offset, png_size = values[MAX_COMPONENTS:]
        if (
            length < 1
            or length > MAX_COMPONENTS
            or any(padded[length:])
            or 0xFE0F in padded[:length]
            or stored_offset != png_offset
            or png_size < 24
            or png_offset + png_size > len(packed)
        ):
            raise ValueError(f"invalid Twemoji entry {index}")
        key = tuple(padded[:length])
        keys.append(key)
        png = packed[png_offset : png_offset + png_size]
        if (
            png[:8] != PNG_SIGNATURE
            or png[12:16] != b"IHDR"
            or struct.unpack(">II", png[16:24]) != (72, 72)
        ):
            raise ValueError(f"invalid Twemoji PNG {index}")
        png_payloads.extend(png)
        png_offset += png_size
    if png_offset != len(packed):
        raise ValueError("Twemoji pack has trailing bytes")
    if len(set(keys)) != len(keys):
        raise ValueError("duplicate Twemoji key")
    if keys != sorted(keys, key=lambda key: (key[0], -len(key), key)):
        raise ValueError("Twemoji keys are not in matcher order")

    singles = sorted(
        key[0]
        for key in keys
        if len(key) == 1 and not 0xE000 <= key[0] <= 0xF8FF
    )
    if catalog_codepoints(args.catalog_header) != singles:
        raise ValueError("generated Twemoji picker catalog is stale")

    expected = {
        "format": "tg3ds-twemoji-pack-v1",
        "upstream": "jdecked/twemoji",
        "upstream_tag": "v17.0.2",
        "upstream_revision": UPSTREAM_REVISION,
        "source_tree_sha256": EXPECTED_TREE_SHA256,
        "source_bytes": str(EXPECTED_SOURCE_BYTES),
        "entry_count": str(len(keys)),
        "single_count": str(sum(len(key) == 1 for key in keys)),
        "catalog_single_count": str(len(singles)),
        "max_components": str(max(len(key) for key in keys)),
        "mapping_sha256": hashlib.sha256(mapping_payload(keys)).hexdigest(),
        "payload_sha256": hashlib.sha256(png_payloads).hexdigest(),
        "pack_bytes": str(len(packed)),
        "pack_sha256": hashlib.sha256(packed).hexdigest(),
    }
    if metadata != expected:
        missing = sorted(set(expected.items()) ^ set(metadata.items()))
        raise ValueError(f"Twemoji manifest mismatch: {missing[:3]}")
    print(
        f"Verified {len(keys)} Twemoji 17.0.2 entries "
        f"({len(singles)} standard single-codepoint picker entries)."
    )


if __name__ == "__main__":
    main()
