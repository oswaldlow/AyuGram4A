# Twemoji 17 packed resource provenance

Current local builds prefer `emoji-apple.pack`; see
`AppleColorEmoji-3DS.SOURCE.md`. This original pinned pack remains unchanged as
the mapping reference and fallback. The Noto-atlas paragraph below describes
the original integration; current fixed atlas cells use Apple artwork.

`twemoji-17.pack` is a deterministic, read-only package of the 72 px PNG
artwork from:

- upstream repository: `jdecked/twemoji`
- upstream tag: `v17.0.2`
- upstream revision: `388f518b756404152f128a3539f5e7f9a6f1ebd6`
- source URL:
  `https://github.com/jdecked/twemoji/tree/388f518b756404152f128a3539f5e7f9a6f1ebd6/assets/72x72`
- graphics license: CC BY 4.0, copied to
  `../licenses/Twemoji-CC-BY-4.0.txt`

The source snapshot contains 4009 PNG files. Its deterministic filename-plus-
payload digest is
`ce369bfc2a998d0831f2e4193e190f5fdf56299a7ecd77f16536a2989b80ec0c`.
The corresponding directory in the native 3DS client TriCord at commit
`07940617fe133797bb72c4e975a03f82d4ff1430` was independently compared against
the official tag: all 4009 filenames and SHA-256 payloads match. TriCord is the
portable architecture reference; the checked-in Telegram 3DS package is built
from the pinned official source.

The pack replaces thousands of loose RomFS directory entries with one file. A
192 KiB fixed-width index is loaded at startup; PNG payloads remain on disk
until a matching grapheme is drawn. The renderer decodes at most one new image
per frame, scales it to 22 px inside a 32-by-32 PICA200 RGBA8 texture, and keeps
at most 64 textures (256 KiB) in an LRU cache. The existing two-page Noto atlas
remains the immediate path for its 840 singles and 41 sequences. Twemoji fills
the real gaps: 587 newer standard singles plus skin-tone, flag, keycap, ZWJ,
and tag sequences. No network fetch is involved.

Rebuild from an exact checkout of the pinned revision:

```sh
python3 tools/build_twemoji_pack.py /path/to/twemoji/assets/72x72 \
  assets/twemoji-17.pack \
  --catalog-header include/tg3ds/ui/twemoji_catalog.hpp \
  --manifest assets/twemoji-17.meta
python3 tools/verify_twemoji_pack.py assets/twemoji-17.meta \
  include/tg3ds/ui/twemoji_catalog.hpp assets/twemoji-17.pack
```

Both the generator and the normal ARM build reject a different source tree,
stale catalog, malformed index, changed mapping, damaged PNG, or mismatched
package digest.
