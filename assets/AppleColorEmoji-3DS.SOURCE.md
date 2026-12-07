# Local Apple Color Emoji artwork

The current local build uses Apple Color Emoji exported through CoreText from
`/System/Library/Fonts/Apple Color Emoji.ttc`, version `21.4d3e1`. The font file is
not shipped. Its SHA-256 and the generated payload hash are pinned in
`emoji-apple.meta.json`.

Apple artwork retains Apple's rights. This local export is not a redistribution
license and must not be described as MIT/Apache/CC-BY artwork. Public distribution
requires an appropriately licensed artwork selection; this document records
provenance, not permission. The unchanged fallback Twemoji artwork remains CC BY
4.0 under `../licenses/Twemoji-CC-BY-4.0.txt`.

`emoji-apple.pack` retains all 4009 normalized keys from the independently verified
Twemoji 17.0.2 pack: 3979 images use Apple artwork; 30 unsupported/nonstandard keys
retain Twemoji. CoreText must shape a single occupied emoji cell; overlapping
zero-advance colour layers are allowed, decomposed multi-cell sequences are not.
The exact fallback keys are in the manifest. Images are trimmed to visible ink,
fit within70px of a72px tile, then stored as256-colour indexed PNG. Perceptual palette selection and dithering use pngquant3.0.3 (speed1). The14,238,007B
pack stays below the existing16MiB reader limit.

The two `emoji-color-atlas-*.rgba8` files are regenerated from the same selected
artwork while preserving the existing840 singles+41 sequences,22px icons,24px
cells and2MiB fixed GPU allocation. Standalone combining U+20E3 is not a complete
emoji and retains its previous Noto fallback glyph. `emoji-color-atlas.meta`
checks the exact pages and unchanged Unicode mapping.

Runtime prefers the Apple pack and falls back to the checked Twemoji pack when
it cannot load. Only one192KiB index is resident. Inline decode retains64 small
slots; single-message emoji gets four independent72px-source slots (at most
256KiB GPU). File reads and decoding use the existing bounded worker.

Reproduce locally:

1. Extract normalized keys from `twemoji-17.pack` as a JSON array of integer arrays.
2. Run `swift tools/export_apple_emoji.swift keys.json source-png` on macOS.
3. Run `python3 tools/build_apple_emoji_pack.py source-png`.
4. Run `python3 tools/verify_apple_emoji_pack.py` and the ordinary atlas verifier.

Do not reuse an export directory across different source fonts. Both build-time
and CIA payload verification include the selected overlay and fixed atlases.
