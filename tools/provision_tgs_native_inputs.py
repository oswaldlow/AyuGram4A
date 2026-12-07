#!/usr/bin/env python3
"""Provision pinned public Telegram TGS examples for native audit scenes50/51.
These are offline test inputs on emulator SD, never packaged in the client.
"""
import argparse
import hashlib
from pathlib import Path
import urllib.request

COMMIT = '80158983dba09d3bf5d96701f21473d6c34bf5f5'
FILES = [('palette.tgs','84c170a1c72c5291ca61430dc575a6dd3a6a391715c36ee77e59a280e5fa1d0c'),
         ('location.tgs','e666d82d2140b42af7719c9cbf14a7bf7a2a4e685b3f02429f76a8cfc002958a')]
parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('sd_directory',type=Path)
parser.add_argument('--cache',type=Path,default=Path('build-ui/tgs-large/public-fixtures'))
args=parser.parse_args()
args.cache.mkdir(parents=True,exist_ok=True)
args.sd_directory.mkdir(parents=True,exist_ok=True)
for index,(name,sha) in enumerate(FILES):
    path=args.cache/name
    if not path.exists():
        url=f'https://raw.githubusercontent.com/telegramdesktop/tdesktop/{COMMIT}/Telegram/Resources/animations/{name}'
        with urllib.request.urlopen(url,timeout=30) as response:data=response.read(65537)
    else:data=path.read_bytes()
    if hashlib.sha256(data).hexdigest()!=sha:raise SystemExit(f'Input hash mismatch: {name}')
    path.write_bytes(data)
    (args.sd_directory/f'qa-large-real-{index}.tgs').write_bytes(data)
print('Two pinned public TGS inputs verified and provisioned; no account data used')
