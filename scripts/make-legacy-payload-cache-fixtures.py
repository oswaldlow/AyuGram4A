#!/usr/bin/env python3
"""Independently encode the documented pre-payload v13/v14 layouts.
No application serializer, binary patching, or current cache output is used.
"""
import hashlib
from pathlib import Path
import struct

ROOT = Path(__file__).resolve().parent.parent

def n(fmt, *values):
    return struct.pack('<' + fmt, *values)

def string(text):
    value = text.encode('utf-8')
    return n('I', len(value)) + value

def input_peer():
    return n('Iqq', 3, 7001, 77)

def message(message_id=0, topic=0):
    peer = n('Iq', 3 if message_id else 0, 7001 if message_id else 0)
    sender = n('Iq', 1 if message_id else 0, 123 if message_id else 0)
    text = 'legacy quote' if message_id else ''
    media = n('Iqqiqiii', 0, 0, 0, 0, 0, 0, 0, 0)
    media += string('') * 5 + n('iiiIII', 0, 0, 0, 0, 0, 0)
    entities = n('I', 1 if message_id else 0)
    if message_id:
        entities += n('Bii', 16, 0, len(text)) + string('') + n('q', 0)
    return (n('iiI', message_id, 1700000000 if message_id else 0, 0) + peer + sender +
            string('') + string(text) + string('') + media + n('iI', 0, 0) + entities + n('i', topic))

def encode(version):
    data = b'TG3DSDC1' + n('IqI', version, 42, 1)
    data += input_peer() + string('Legacy forum') + n('I', 18)
    data += n('I', 1) + input_peer() + n('I', 0)  # recents, top peers
    data += n('I', 2)  # self + forum histories
    data += n('IBBHi', 0, 0, 0, 0, 0) + message()
    data += n('IBBHi', 0, 0, 0, 0, 3) + message(30, 10)
    data += n('Iiiiii', 1, 100, 0, 1700000000, 1, 3)
    data += n('Iqi', 1, 7001, 150)  # channel cursor
    data += n('Iiiiiii', 2, 0, 0, 0, 0, 0, 0)  # read ledgers
    data += n('III', 0, 0, 0)  # archive, recent pins, archive pins
    data += n('I', 1) + input_peer() + n('iBBHI', 1, 1, 0, 0, 1)
    data += n('iiiiiiiiiqI', 10, 1700000000, 30, 27, 30, 3, 0, 0, 0, 0, 0)
    data += string('Legacy topic') + message(30, 10)
    data += n('I', 1) + input_peer() + n('iBBHI', 10, 1, 0, 0, 1) + message(30, 10)
    if version == 14:
        data += n('iii', 29, 27, 30)
    return data + hashlib.sha256(data).digest()

for version in (13, 14):
    path = ROOT / f'tests/fixtures/dialog-cache-v{version}-independent.bin'
    path.write_bytes(encode(version))
    print(path.name, len(path.read_bytes()), hashlib.sha256(path.read_bytes()).hexdigest())
