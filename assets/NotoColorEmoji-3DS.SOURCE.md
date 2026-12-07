# Historical Noto colour emoji atlas provenance

The current local atlas uses Apple artwork: see `AppleColorEmoji-3DS.SOURCE.md`.
The following describes the prior atlas and the remaining standalone U+20E3
fallback. It is not the provenance of all current atlas cells.

`emoji-color-atlas-0.rgba8` and `emoji-color-atlas-1.rgba8` are fixed-size
PICA200 texture payloads derived from the 128 px Noto Emoji PNG artwork at:

- upstream repository: `googlefonts/noto-emoji`
- upstream path: `png/128`
- upstream revision: `2f1ffdd6fbbd05d6f382138a3d3adcd89c5ce800`
- source URL: `https://github.com/googlefonts/noto-emoji/tree/2f1ffdd6fbbd05d6f382138a3d3adcd89c5ce800/png/128`
- license: Apache License 2.0, copied to
  `../licenses/NotoEmoji-Apache-2.0.txt`

The generator reads the 840-codepoint order from
`../include/tg3ds/ui/emoji_support.hpp`, then appends all 41 multi-codepoint
images from this pinned source snapshot: 12 keycaps, 10 flags, and 19 ZWJ
combinations. It writes their normalized longest-first lookup table to
`../include/tg3ds/ui/emoji_sequence_support.hpp`, scales every source image
into a 22-by-22 icon with a transparent sampling border, and writes two
512-by-512 GPU_RGBA8 pages in native PICA200 tiled order. The resulting 881
entries still fit the original two-page allocation. Runtime texture memory is
fixed at 2 MiB; no source PNG decoder or thousands of loose files ship in
RomFS.

Rebuild from a checkout of that exact upstream revision with Pillow installed:

```sh
python3 tools/build_color_emoji_atlas.py /path/to/noto-emoji/png/128 \
  include/tg3ds/ui/emoji_support.hpp \
  assets/emoji-color-atlas-0.rgba8 assets/emoji-color-atlas-1.rgba8 \
  --sequence-header include/tg3ds/ui/emoji_sequence_support.hpp \
  --manifest assets/emoji-color-atlas.meta
python3 tools/verify_color_emoji_atlas.py assets/emoji-color-atlas.meta \
  include/tg3ds/ui/emoji_support.hpp \
  include/tg3ds/ui/emoji_sequence_support.hpp \
  assets/emoji-color-atlas-0.rgba8 assets/emoji-color-atlas-1.rgba8
```

The checked-in payload digests are recorded in `emoji-color-atlas.meta` and
verified against both pages and the current support-table order before every
3DS build.
