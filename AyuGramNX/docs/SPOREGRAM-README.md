<div align="center">

# Sporegram

**Telegram on a Nintendo Switch you already own.**

Sign in with a QR code, read and write, send photos from the console album,
record voice messages, take calls. Handheld and docked, buttons and touch.

[Русский](README.ru.md) · [Download](../../releases/latest) · [Build from source](#building-from-source) · [Licence](LICENSE)

![Platform](https://img.shields.io/badge/Nintendo_Switch-homebrew-30343c?style=flat-square)
![Licence](https://img.shields.io/badge/licence-GPL--3.0-30343c?style=flat-square)

</div>

<table>
<tr>
<td align="center"><img src="screenshots/01_chats.png" width="420" alt="Chat list with the connection status and section tabs"></td>
<td align="center"><img src="screenshots/02_conversation.png" width="420" alt="A conversation with replies, reactions and the compose row"></td>
</tr>
<tr>
<td align="center"><img src="screenshots/03_login_proxy.png" width="420" alt="QR sign-in with the proxy button"></td>
<td align="center"><img src="screenshots/04_settings_proxy.png" width="420" alt="Settings, proxy section"></td>
</tr>
<tr>
<td align="center"><img src="screenshots/05_group.png" width="420" alt="A group chat with sender names"></td>
<td align="center"><img src="screenshots/06_buttons.png" width="420" alt="All buttons for the current screen, behind the minus key"></td>
</tr>
</table>

<sub>Rendered from the real interface code with fictional data (<code>scripts/host-preview.sh</code>).</sub>

---

## What this is

Sporegram is a **Nintendo Switch port of [AAhead](https://github.com/Memetrix/telegram-3ds)**,
the Telegram client for the New Nintendo 3DS by **Alex Gakh (Memetrix)**.

Everything below the interface comes from there and is unchanged in substance:
the MTProto transport, the application layer, storage, calls, and the text
engine that does UTF-8, wrapping and Telegram's entities. That part was already
proven against Telegram on real hardware, which is the only reason a port was
affordable at all.

The interface is new. AAhead's views are composed for two stacked 400×240
panels; reshaping them into one 1280×720 screen turned out to cost more than
writing an interface meant for it. So `switch/` is written from scratch on SDL2
and FreeType, and none of `source/ui/`'s views are linked.

Sporegram is licensed **GPL-3.0**, like its upstream, and the whole source is
here.

---

## Before you start

- A Switch running custom firmware with a homebrew menu (Atmosphère + hbmenu).
- An internet connection. There is no offline mode beyond cached history.
- **Your own Telegram api_id** — see below. This takes about three minutes.
- For voice messages and calls: a headset in the jack or a USB microphone.
  **The console has no built-in microphone.**

---

## Install

1. Copy `sporegram.nro` to `sdmc:/switch/` on your SD card.
2. Create `sdmc:/switch/sporegram/api.txt` with your own credentials (next
   section). If you launch without it, Sporegram writes a template there for you
   to fill in.
3. Launch it from hbmenu. **Hold R while opening a game** rather than entering
   hbmenu through the album applet — that route gives the process far more heap,
   and Sporegram uses it for video and animated stickers.
4. On your phone: Telegram → Settings → Devices → Link Desktop Device, and scan
   the code. A cloud password is asked for through the console keyboard if you
   have two-step verification on.

## Your own Telegram key

Sporegram ships **without** Telegram application credentials, and this is
deliberate.

An `api_id`/`api_hash` compiled into a binary is not hidden. The hash is a plain
32-character string that `strings` finds in a single pass, and obfuscating it
would change nothing — whatever the program can decode, so can a person holding
the program. A key published that way belongs to everyone who downloaded the
file, while the account it is registered to belongs to one person. So there is
no key in this download; you bring your own, and it stays yours.

1. Open [my.telegram.org](https://my.telegram.org) → **API development tools**.
2. Create an application. Any name will do.
3. Write the two values into `sdmc:/switch/sporegram/api.txt`:

```
api_id=1234567
api_hash=0123456789abcdef0123456789abcdef
```

Order does not matter. Blank lines, `#` comments, spaces around `=`, quotes and
Windows line endings are all fine. Restart Sporegram.

---

## What it does

**Sign in.** QR code, cloud password, sessions that survive a reboot. The
session file on the card is encrypted and bound to this console; if the console
gives nothing bindable to derive a key from, the settings screen says so rather
than pretending. An optional passcode — four buttons in any order — locks the
app itself.

**Chats.** Two panes at once, list and conversation. Sections for All, Private,
Groups, Channels and Archive, plus a chip for each of your Telegram folders.
Unread counts, pinning, muting, deleting a chat, forum topics, Saved Messages,
profiles. Avatars are real and cached on the card.

**Messages.** Bold, italic, monospace, links, quotes, spoilers, premium emoji.
Replies, editing, deleting, forwarding with an optional anonymous flag,
reactions from the chat's own set, bot inline buttons. Type with the console
keyboard or with the drawn one, which has emoji and stickers in its own tabs.

**Media.** Photo thumbnails in the bubble and a full-screen viewer; albums;
video playback through ffmpeg with the audio clock driving it. Send screenshots
and clips **straight from the console album**, filtered by game with real game
names — the one thing this client has that a phone does not.

**Voice and calls.** Record and send voice messages, play back the ones you
receive, and transcribe them if your account is Telegram Premium. Voice calls
work: dial, answer, mute, hang up, with the four-emoji key check on screen.

**Proxy.** SOCKS5, HTTP CONNECT and MTProto proxies — plain, `dd` and
fake-TLS `ee` secrets. Paste a `tg://proxy` / `t.me/socks` link, load one from
`proxy.txt`, or fill the fields in by hand. Available on the sign-in screen
(**Y**) before you have an account, and under Settings → Proxy afterwards; the
link is kept alive with pings so a public proxy does not drop it mid-login.

**Two languages.** Russian and English, switchable from the login screen before
you have an account and from Settings afterwards.

**Four accounts.** Each with its own session, cache and drafts. The list shows
who is in each slot and how many are in use.

**Touch.** In handheld, everywhere — rows, messages, keys, menus, settings. Every
touch target is also reachable with the pad; nothing is touch-only.

---

## What it does not do

An honest list. These are absences in the client, not things hidden behind a
setting.

- **No search at all** — neither global nor within a chat. You can reach a chat
  you have never opened only through an `@username` or a `t.me` link inside a
  message.
- **No notifications.** Nothing reaches the home menu or arrives while the app
  is closed. There is only a sound while Sporegram is open and in front.
- **No web page previews and no mini-apps.** The application layer discards
  them. A link is shown as a QR code to scan with a phone instead, because the
  console's web applet cannot be launched from a homebrew NRO.
- **No secret chats.**
- **No member lists** for groups and supergroups — the profile shows counts
  only, and for the same reason there are no "admin" badges beside authors.
- **No typing indicator, no GIFs.**
- **Sending files is limited to the console album** (screenshots and clips), up
  to 64 MB. There is no general file browser.
- **No privacy settings, no session management, no folder editing.** Existing
  folders are shown and filtered; they cannot be created or changed here.
- **Dark theme only.**
- Nothing suspends: closing the lid does not keep the connection alive.

Emulators are not supported and never were — every line of this was tested on
hardware.

---

## On the SD card

Everything lives under `sdmc:/switch/sporegram/`:

| Path | What |
| --- | --- |
| `api.txt` | your Telegram application credentials |
| `proxy.txt` | the proxy, shared by all accounts: a `tg://proxy` link or `key=value` lines |
| `log.txt` | the log — flushed line by line, so the last line survives a crash |
| `session.tgs` | the authorisation key, encrypted at rest where possible |
| `preferences.bin` | language, notification sound, media retention |
| `passcode.bin` | a salted hash of the app passcode, never the passcode |
| `muted.bin` | per-chat mute, local to this console |
| `account.txt`, `active-account` | which account is in this slot, and which slot is current |
| `cache/` | avatars, downloads, the dialog backup, the outbox |
| `voice/` | voice messages you recorded |
| `account2/`, `account3/`, `account4/` | the other slots, each with its own `cache/` |

The console album at `sdmc:/Nintendo/Album` is read and never written.

**Keep your SD card private.** A session is an account.

---

## Building from source

Everything cross-compiles inside devkitPro's container; nothing needs to be
installed on the host but Docker and Git.

```sh
git clone --recurse-submodules <this repository>
cd sporegram

docker run --rm -v "$PWD":/project -w /project devkitpro/devkita64 bash -c '
  dkp-pacman -Sy --noconfirm >/dev/null 2>&1
  dkp-pacman -S --noconfirm switch-sdl2 switch-freetype switch-harfbuzz \
      switch-mbedtls switch-libopus switch-opusfile switch-libogg \
      switch-mpg123 switch-libvorbisidec switch-zlib switch-ffmpeg \
      switch-pkg-config >/dev/null 2>&1
  bash /project/scripts/build-sporegram.sh'
```

The result is `sporegram.nro` in the project root. The build prints
`credentials: runtime (sdmc:/switch/sporegram/api.txt)` — that is the normal,
publishable build, and it contains no keys.

A personal build can compile credentials in instead, which saves creating
`api.txt` on every console you use. It is opt-in on purpose:

```sh
export TELEGRAM_API_ID=... TELEGRAM_API_HASH=...
SPOREGRAM_BAKE_CREDENTIALS=1 bash scripts/build-sporegram.sh
```

That build prints `credentials: BAKED IN — this binary must not be published`,
and it means it.

Host-side tests, which cover the protocol, storage and text layers:

```sh
bash scripts/test-host.sh
```

---

## Licence and credits

Sporegram is **GPL-3.0**. See [LICENSE](LICENSE).

It is a port of **[AAhead](https://github.com/Memetrix/telegram-3ds)** by
**Alex Gakh (Memetrix)**, GPL-3.0, and would not exist without it. Upstream's own
readme is kept at [docs/AAHEAD-README.md](docs/AAHEAD-README.md) and its credits
at [docs/CREDITS.md](docs/CREDITS.md).

What this port changed: the whole interface is new (`switch/`), the media
pipeline moved to SDL2, FreeType and ffmpeg, audio capture and playback are
written against the Switch's own `audin`/`audout`, and the application layer was
extended where the Switch needed it — album sending, chat folders, message
transcription, chat and message deletion, and runtime credentials.

Bundled third-party components keep their own terms; the texts are in
[`licenses/`](licenses/). Two that ask for it by name:

- **Twemoji** emoji artwork — © Twitter, Inc. and other contributors, licensed
  under [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/).
- **mpg123** is LGPL-2.1 and statically linked; its notice travels with every
  redistribution.

The 3DS-only colour emoji artwork that upstream ships is **not** included here:
Sporegram does not use it and it is not ours to redistribute.

Fonts are Noto Sans (OFL-1.1) and Telegram's own faces.

---

## Support the work

Sporegram is free and always will be. If it earned it:

- **Boosty** — <https://boosty.to/fspores>
- **USDT (TRC-20 only)** — `TZ5kQSx4HSe8GWr9SfVunYJDofcGLtPWZ7`
- **Channel** — <https://t.me/fspores>

The same three are in the app under Settings → About, as codes you can scan.

---

<sub>Sporegram is an independent, unofficial Telegram client. It is not
affiliated with, endorsed by, or connected to Telegram or Nintendo. Telegram and
Nintendo names and marks belong to their respective owners.</sub>
