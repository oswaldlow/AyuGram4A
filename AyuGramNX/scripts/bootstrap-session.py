#!/usr/bin/env python3
"""Create a reusable Telegram auth session and a compact 3DS session file."""

from __future__ import annotations

import asyncio
import getpass
import hashlib
import json
import os
from pathlib import Path
import struct
import sys
import tempfile

import qrcode
from telethon import TelegramClient
from telethon.errors import SessionPasswordNeededError


ROOT = Path(__file__).resolve().parents[1]
SECRETS = ROOT / ".secrets"
TELETHON_SESSION = SECRETS / "telegram-3ds-bootstrap"
PORTABLE_SESSION = SECRETS / "telegram-3ds-session.tgs"
SESSION_INFO = SECRETS / "telegram-3ds-session-info.json"
MAGIC = b"TG3DSES1"
FORMAT_VERSION = 1


def required_value(name: str, prompt: str, *, secret: bool = False) -> str:
    value = os.environ.get(name, "").strip()
    if value:
        return value
    reader = getpass.getpass if secret else input
    while not value:
        value = reader(prompt).strip()
    return value


def clear_terminal() -> None:
    print("\033[2J\033[H", end="", flush=True)


def show_qr(url: str) -> None:
    qr = qrcode.QRCode(border=1)
    qr.add_data(url)
    qr.make(fit=True)
    clear_terminal()
    print("Telegram -> Settings -> Devices -> Link Desktop Device\n")
    qr.print_ascii(invert=True)
    print("\nScan the QR code. It refreshes automatically when it expires.")


def atomic_write(path: Path, payload: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as handle:
        handle.write(payload)
        handle.flush()
        os.fsync(handle.fileno())
        temp_path = Path(handle.name)
    temp_path.chmod(0o600)
    temp_path.replace(path)


def export_portable_session(client: TelegramClient, api_id: int, user_id: int) -> None:
    session = client.session
    auth_key = session.auth_key
    if auth_key is None or len(auth_key.key) != 256:
        raise RuntimeError("Telegram did not provide a 256-byte auth key")

    address = session.server_address.encode("ascii")
    if len(address) > 0xFFFF:
        raise RuntimeError("DC address is unexpectedly long")

    header = MAGIC + struct.pack(
        "<IiHHiqHH",
        FORMAT_VERSION,
        int(session.dc_id),
        int(session.port),
        len(address),
        api_id,
        user_id,
        len(auth_key.key),
        0,
    )
    body = header + address + auth_key.key
    atomic_write(PORTABLE_SESSION, body + hashlib.sha256(body).digest())

    info = {
        "format": "TG3DSES1",
        "version": FORMAT_VERSION,
        "dc_id": int(session.dc_id),
        "server_address": session.server_address,
        "port": int(session.port),
        "api_id": api_id,
        "user_id": user_id,
        "auth_key_sha256": hashlib.sha256(auth_key.key).hexdigest(),
        "portable_file": str(PORTABLE_SESSION),
        "telethon_session": str(TELETHON_SESSION.with_suffix(".session")),
    }
    atomic_write(SESSION_INFO, (json.dumps(info, indent=2) + "\n").encode())


async def authorize(client: TelegramClient) -> None:
    await client.connect()
    if await client.is_user_authorized():
        return

    while not await client.is_user_authorized():
        login = await client.qr_login()
        show_qr(login.url)
        try:
            await login.wait(timeout=55)
        except asyncio.TimeoutError:
            continue
        except SessionPasswordNeededError:
            clear_terminal()
            password = getpass.getpass("Telegram 2FA password: ")
            await client.sign_in(password=password)


async def main() -> int:
    SECRETS.mkdir(parents=True, exist_ok=True)
    SECRETS.chmod(0o700)

    try:
        api_id = int(required_value("TELEGRAM_API_ID", "Telegram API ID: "))
    except ValueError:
        print("API ID must be an integer", file=sys.stderr)
        return 2
    api_hash = required_value(
        "TELEGRAM_API_HASH", "Telegram API hash: ", secret=True
    )

    client = TelegramClient(str(TELETHON_SESSION), api_id, api_hash)
    try:
        await authorize(client)
        me = await client.get_me()
        if me is None:
            raise RuntimeError("Telegram authorization succeeded without a user")
        export_portable_session(client, api_id, int(me.id))
        clear_terminal()
        print("Telegram session ready.\n")
        print(f"Account: {getattr(me, 'first_name', '')} (user {me.id})")
        print(f"3DS session: {PORTABLE_SESSION}")
        print(f"Session info: {SESSION_INFO}")
        print("\nThe auth key was not printed. Keep .secrets private.")
        return 0
    finally:
        await client.disconnect()


if __name__ == "__main__":
    raise SystemExit(asyncio.run(main()))
