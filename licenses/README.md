# Licences

This application links the components below. Because `vendor/Universal-Core`
is GPLv3 and is linked into the executable, the application code is distributed under GNU GPLv3 (see `../LICENSE`),
and corresponding source is offered with binary releases. Bundled artwork
retains its separate terms; GPLv3 does not license third-party artwork.

| Component | Licence | How it is used |
|---|---|---|
| Universal-Core | GPL-3.0 | UI shell, input, overlays — the reason the whole work is GPLv3 (3DS only; the Switch build does not link it, but the GPLv3 grant on the application's own code is what binds either way) |
| libctru | zlib | 3DS system library |
| citro3d / citro2d | zlib | GPU and 2D drawing |
| mbedTLS | Apache-2.0 | MTProto crypto primitives |
| curl | curl/MIT | HTTPS transfers |
| zlib | zlib | compression |
| opus | BSD-3-Clause | call codec, built fixed-point |
| opusfile | BSD-3-Clause | voice message decoding |
| libogg | BSD-3-Clause | Ogg container |
| libvorbisidec (tremor) | BSD-3-Clause | Vorbis decoding |
| mpg123 | LGPL-2.1 | MP3 decoding in `source/ui/audio_decoder.cpp` |
| speexdsp | BSD-3-Clause | echo cancellation and resampling |
| libwebp | BSD-3-Clause | WebP stickers and images |
| ThorVG | MIT | animated sticker rendering |
| stb_image | MIT | JPEG/PNG decoding |
| Noto Sans / Noto Emoji | OFL-1.1 / Apache-2.0 | bundled fonts |
| Apple Color Emoji | Proprietary Apple artwork; no redistribution licence granted by this project | emoji pack and atlas; see `../assets/AppleColorEmoji-3DS.SOURCE.md` |
| Twemoji | CC-BY-4.0 | emoji artwork, attribution required |
| Unicode data | Unicode licence | emoji and script tables |

The Nintendo Switch port (`switch/`) links four more, which the 3DS build does
not. Their texts are beside this file.

| Component | Licence | How it is used |
|---|---|---|
| SDL2 | Zlib | window, renderer, input and audio on the Switch |
| FreeType | FTL or GPL-2.0, at your option — taken here under the FTL | glyph rasterising |
| HarfBuzz | MIT (Old) | text shaping |
| FFmpeg | LGPL-2.1-or-later in its default configuration, statically linked | video playback, WebM stickers, audio decoding |

FFmpeg is LGPL and statically linked, which is compatible here for the same
reason mpg123 is: the whole work is offered under the GPL with its complete
corresponding source, so the relinking right the LGPL reserves is satisfied by
that source being published.

The Apple Color Emoji artwork listed above is **not** distributed with the
Switch port. Sporegram does not use it — the build never places it in romfs —
and `../assets/AppleColorEmoji-3DS.SOURCE.md` records that no redistribution
licence was ever granted for it.

mpg123 is LGPL-2.1 and is statically linked. That is compatible with GPLv3
here because the whole work is offered under the GPL with its source, but the
notice above must stay with any redistribution.

Twemoji requires visible attribution to Twitter, Inc. and other contributors.
