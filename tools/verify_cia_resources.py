#!/usr/bin/env python3
"""Check that an unencrypted CIA carries every required generated resource."""

import argparse
from pathlib import Path


REQUIRED_RESOURCES = (
    "telegram-ui.bcfnt",
    "telegram-ui-11.bcfnt",
    "telegram-bold.bcfnt", "telegram-italic.bcfnt",
    "telegram-bold-italic.bcfnt", "telegram-mono.bcfnt",
    "emoji-color-atlas-0.rgba8",
    "emoji-color-atlas-1.rgba8",
    "twemoji-17.pack",
    "emoji-apple.pack",
)


def verify(cia: Path, romfs: Path) -> None:
    packed = cia.read_bytes()
    for name in REQUIRED_RESOURCES:
        source = romfs / name
        if not source.is_file() or source.stat().st_size == 0:
            raise ValueError(f"missing CIA packaging input: {name}")
        # This project's makerom target is explicitly unencrypted. RomFS stores
        # file names as UTF-16LE and file payloads without compression. Check the
        # exact built bytes, not merely a string or the total package size.
        if name.encode("utf-16-le") not in packed:
            raise ValueError(f"CIA has no RomFS file name: {name}")
        if source.read_bytes() not in packed:
            raise ValueError(f"CIA has missing or stale resource bytes: {name}")
    print(f"CIA resources verified: {len(REQUIRED_RESOURCES)} complete files")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cia", type=Path)
    parser.add_argument("romfs", type=Path)
    args = parser.parse_args()
    verify(args.cia, args.romfs)
