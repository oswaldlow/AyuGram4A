#!/usr/bin/env python3
"""Install the native Telegram 3DS build through 3DS microSD Management.

The helper deliberately uploads the private MTProto session directly from the
local secret store to the console. It never copies it to Docker, a staging
directory, or stdout.
"""

from __future__ import annotations

import argparse
import ntpath
import os
import sys
from pathlib import Path
from typing import Callable


ROOT = Path(__file__).resolve().parent.parent
DEFAULT_CLIENT_ROOT = ROOT.parent / "3ds-stereo-lab" / "tools" / "n3ds_smb"


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Deploy Telegram 3DS over the console's microSD Management SMB share."
    )
    parser.add_argument("--ip", help="3DS local IP; pass together with --name")
    parser.add_argument("--name", help="3DS SMB name; pass together with --ip")
    parser.add_argument(
        "--client-root",
        type=Path,
        default=Path(os.environ.get("N3DS_SMB_ROOT", DEFAULT_CLIENT_ROOT)),
        help="Path to the local n3ds_smb checkout",
    )
    parser.add_argument(
        "--session",
        type=Path,
        default=ROOT / ".secrets" / "telegram-3ds-session.tgs",
        help="Existing local Telegram session file",
    )
    parser.add_argument("--no-session", action="store_true", help="Deploy public files only")
    parser.add_argument(
        "--home-menu",
        action="store_true",
        help="Also upload the installable CIA to the SD card's /cias directory",
    )
    return parser.parse_args()


def ensure_directory(client, path: str) -> None:
    parent, name = ntpath.split(path.rstrip("\\"))
    parent = parent or "\\"
    names = {entry["name"].casefold() for entry in client.listdir(parent)}
    if name.casefold() not in names:
        client.mkdir(path)


def ensure_parent_directories(client, remote: str) -> None:
    parent = ntpath.dirname(remote)
    current = ""
    for component in parent.split("\\"):
        if not component:
            continue
        current += "\\" + component
        ensure_directory(client, current)


def remote_file_size(client, remote: str) -> int | None:
    parent, name = ntpath.split(remote)
    parent = parent or "\\"
    for entry in client.listdir(parent):
        if not entry["is_dir"] and entry["name"].casefold() == name.casefold():
            return int(entry["size"])
    return None


def upload_and_verify(client, local: Path, remote: str) -> int:
    expected_size = local.stat().st_size
    with local.open("rb") as stream:
        byte_count = client.put_file(remote, stream)
    if byte_count != expected_size:
        raise IOError(f"short upload for {local.name}: {byte_count} bytes")

    remote_size = remote_file_size(client, remote)
    if remote_size != expected_size:
        raise IOError(
            f"remote verification failed for {ntpath.basename(remote)}: "
            f"expected {expected_size} bytes, got {remote_size}"
        )
    return byte_count


def replace_file(client, local: Path, remote: str) -> int:
    temporary = remote + ".upload"

    try:
        client.delete(temporary)
    except OSError:
        pass

    # microSD Management's SMB1 server often completes SMB_COM_RENAME but
    # never returns its response. A staged, verified direct overwrite is more
    # recoverable: the console is in file-sharing mode while this runs, and a
    # retry can always resume from the complete .upload file.
    upload_and_verify(client, local, temporary)
    byte_count = upload_and_verify(client, local, remote)

    try:
        client.delete(temporary)
    except OSError:
        # A stale staging file is harmless. The installed target was already
        # verified and the next deployment cleans it up before writing.
        pass
    return byte_count


def deploy_with_retry(
    connect: Callable[[], object], local: Path, remote: str, attempts: int = 2
) -> int:
    errors: list[str] = []
    for _ in range(attempts):
        client = connect()
        try:
            ensure_parent_directories(client, remote)
            return replace_file(client, local, remote)
        except (OSError, RuntimeError, TimeoutError) as error:
            errors.append(str(error) or type(error).__name__)
        finally:
            client.close()
    raise IOError(
        f"could not deploy {ntpath.basename(remote)} after {attempts} attempts: "
        + "; ".join(errors)
    )


def main() -> int:
    args = parse_args()
    if bool(args.ip) != bool(args.name):
        raise SystemExit("--ip and --name must be used together")

    client_root = args.client_root.resolve()
    if not client_root.is_dir():
        raise SystemExit(f"n3ds_smb checkout not found: {client_root}")
    sys.path.insert(0, str(client_root))
    from n3ds_smb import N3DSClient, discover_3ds

    artifacts = [
        (ROOT / "dist" / "Telegram-3DS.3dsx", r"\3ds\telegram-3ds\Telegram-3DS.3dsx"),
        (ROOT / "dist" / "Telegram-3DS.smdh", r"\3ds\telegram-3ds\Telegram-3DS.smdh"),
    ]
    if args.home_menu:
        artifacts.append((ROOT / "dist" / "Telegram-3DS.cia", r"\cias\Telegram-3DS.cia"))
    if not args.no_session:
        artifacts.append((args.session, r"\3ds\telegram-3ds\session.tgs"))

    missing = [str(local) for local, _ in artifacts if not local.is_file()]
    if missing:
        raise SystemExit("Missing deployment input(s):\n" + "\n".join(missing))

    if args.ip:
        ip, name = args.ip, args.name
    else:
        ip, name = discover_3ds()

    def connect():
        client = N3DSClient(ip, name, timeout=30)
        client.connect()
        return client

    uploaded = []
    for local, remote in artifacts:
        uploaded.append((ntpath.basename(remote), deploy_with_retry(connect, local, remote)))

    client = connect()
    try:
        for (_, remote), (_, expected_size) in zip(artifacts, uploaded):
            if remote_file_size(client, remote) != expected_size:
                raise IOError(f"remote verification failed for {ntpath.basename(remote)}")
    finally:
        client.close()

    public_size = next(
        size for remote_name, size in uploaded if remote_name.endswith(".3dsx")
    )
    print(f"Deployed Telegram-3DS.3dsx ({public_size:,} bytes) to {name}")
    if args.home_menu:
        cia_size = next(
            size for remote_name, size in uploaded if remote_name.endswith(".cia")
        )
        print(
            f"Staged /cias/Telegram-3DS.cia ({cia_size:,} bytes) for FBI installation"
        )
    if not args.no_session:
        print("Protected session installed directly on the console")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
