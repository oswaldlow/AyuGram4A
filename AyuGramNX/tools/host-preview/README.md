# Host preview

Renders the real Switch interface (`switch/ui/*`, unmodified) on a Linux host
to PNG, with fictional fixture data, so UI work can be checked without a console.

    scripts/host-preview.sh                 # build (incremental) + render every scene
    scripts/host-preview.sh 04 settings_7   # only scenes whose name contains a filter
    scripts/host-preview.sh --build-only

Output: `$PREVIEW_OUT` (default `/var/minis/workspace/sporegram-preview/`).
Objects: `build-host-preview/` (git-ignored by `/build-*/`).

Needs: g++, cmake, ninja, sdl2-dev, freetype-dev, ffmpeg-dev, mbedtls-dev,
opus-dev, libogg-dev, zlib-dev, py3-pillow, font-dejavu (fallback for ↑↓←→,
which the console gets from its system font and NotoSans lacks).

| file | role |
|---|---|
| `switch.h` | libnx stand-in: types, real `HidNpadButton_*` bits, declarations |
| `source/platform/proxy.cpp` | linked for real (parse/save/summary of the proxy settings; built with `MBEDTLS_ALLOW_PRIVATE_ACCESS` for the host's mbedtls 3) |
| `switch_stubs.cpp` | no-op services; `pl` serves `SPOREGRAM_PREVIEW_FALLBACK_FONTS`; `tg3ds::platform` clock/RNG (network.cpp not linked) |
| `mbedtls_compat.h` | maps mbedtls 2.x `_ret` names onto the host's 3.x (force-included) |
| `fixture.cpp/.hpp` | fictional account, 10 dialogs, archive, scripted histories |
| `preview.cpp` | software renderer on a 1280×720 surface, fake controller, scene scripts |
| `bmp2png.py` | BMP → PNG plus a colour-count sanity check per frame |

Scenes are button scripts fed to `Shell::handle_input` with the same
input → pump → dispatch → draw loop as `switch/main_sporegram.cpp`. To add one,
append to `scenes()` in `preview.cpp`. `romfs:/` and `sdmc:/` paths resolve
because the binary runs inside `build-host-preview/run/`, which contains
directories literally named `romfs:` and `sdmc:`.

Env: `SPOREGRAM_PREVIEW_PHOTO` (image used for the photo message; defaults to
`screenshots/02_voice.jpg`), `SPOREGRAM_PREVIEW_FALLBACK_FONTS` (colon list,
one per PlSharedFontType slot), `TZ` (default Europe/Moscow), `SDL_VIDEODRIVER`.
