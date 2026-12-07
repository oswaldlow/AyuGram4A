#!/usr/bin/env python3
"""Offline regression checks for the resilient 3DS SMB deployer."""

from __future__ import annotations

import importlib.util
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parent.parent
SPEC = importlib.util.spec_from_file_location(
    "telegram_3ds_deploy", ROOT / "scripts" / "deploy-3ds.py"
)
assert SPEC is not None and SPEC.loader is not None
deploy = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(deploy)


class FakeClient:
    def __init__(self, fail_first_write: bool = False):
        self.files: dict[str, bytes] = {}
        self.directories = {"\\", "\\3ds", "\\3ds\\telegram-3ds"}
        self.fail_first_write = fail_first_write
        self.closed = False

    def listdir(self, path: str):
        prefix = path.rstrip("\\") + "\\"
        rows = []
        for directory in self.directories:
            parent, basename = directory.rsplit("\\", 1)
            if basename and parent + "\\" == prefix:
                rows.append({"name": basename, "size": 0, "is_dir": True})
        for name, data in self.files.items():
            parent, basename = name.rsplit("\\", 1)
            if parent + "\\" == prefix:
                rows.append({"name": basename, "size": len(data), "is_dir": False})
        return rows

    def mkdir(self, path: str):
        self.directories.add(path)

    def delete(self, path: str):
        if path not in self.files:
            raise OSError("not found")
        del self.files[path]

    def put_file(self, path: str, stream):
        if self.fail_first_write:
            self.fail_first_write = False
            raise OSError("synthetic SMB disconnect")
        data = stream.read()
        self.files[path] = data
        return len(data)

    def close(self):
        self.closed = True


def main() -> None:
    with tempfile.TemporaryDirectory() as temp_dir:
        local = Path(temp_dir) / "Telegram-3DS.3dsx"
        local.write_bytes(b"native-3ds-build")

        client = FakeClient()
        size = deploy.replace_file(client, local, r"\3ds\telegram-3ds\Telegram-3DS.3dsx")
        assert size == local.stat().st_size
        assert client.files[r"\3ds\telegram-3ds\Telegram-3DS.3dsx"] == local.read_bytes()
        assert r"\3ds\telegram-3ds\Telegram-3DS.3dsx.upload" not in client.files

        first = FakeClient(fail_first_write=True)
        second = FakeClient()
        clients = iter((first, second))
        size = deploy.deploy_with_retry(
            lambda: next(clients), local, r"\3ds\telegram-3ds\Telegram-3DS.3dsx"
        )
        assert size == local.stat().st_size
        assert first.closed and second.closed
        assert second.files[r"\3ds\telegram-3ds\Telegram-3DS.3dsx"] == local.read_bytes()

        cia = Path(temp_dir) / "Telegram-3DS.cia"
        cia.write_bytes(b"installable-home-menu-build")
        home_menu = FakeClient()
        size = deploy.deploy_with_retry(
            lambda: home_menu, cia, r"\cias\Telegram-3DS.cia"
        )
        assert size == cia.stat().st_size
        assert r"\cias" in home_menu.directories
        assert home_menu.files[r"\cias\Telegram-3DS.cia"] == cia.read_bytes()

    print("3DS deploy tests passed")


if __name__ == "__main__":
    main()
