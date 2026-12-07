# Build AAhead

The release is a CIA for the New Nintendo 3DS family. The build uses devkitARM,
libctru, citro2d/citro3d and vendored media libraries. The checked-in banner is
ready to package; Blender is not needed to build the application.

## macOS + Docker

Install Docker, Git and Python 3, then start Docker. Clone with submodules:

```sh
git clone --recurse-submodules https://github.com/Memetrix/telegram-3ds.git
cd telegram-3ds
```

For a login-capable build, obtain your own application credentials from
https://my.telegram.org/apps and set `TELEGRAM_API_ID` and `TELEGRAM_API_HASH`
in your shell. Do not commit credentials or account sessions.

```sh
sh scripts/build-3ds.sh --hardware-cia
```

The script uses `devkitpro/devkitarm:latest`. Output:
`build-ui/hardware/Telegram-3DS.cia`. Toolchain updates can change binary hashes;
this is a source build, not a claim of bit-for-bit reproducibility.

On a configured devkitPro host, `make` builds the application; inspect
`scripts/build-3ds.sh` and `scripts/package-cia.sh` for dependency and CIA
packaging steps. The staging script currently assumes macOS `/private/tmp`.

## Checks

`scripts/test-host.sh` runs the main host suite. Focused scripts under `scripts/`
cover messaging, storage and calls. `scripts/run-ui-smoke.sh` builds and launches
a demo fixture in Azahar. Emulator results do not replace real-console testing.

## Source distribution

Clone recursively, or use the release's full-source archive, which includes the
pinned submodule contents. GitHub's automatic source archives omit submodules.
Third-party components and artwork retain their own terms; see `../licenses/`.
