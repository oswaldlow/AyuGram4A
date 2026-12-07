#!/usr/bin/env python3
"""Validate the Apple overlay against the canonical complete Unicode mapping."""
import argparse, hashlib, json, struct, zlib
from pathlib import Path

def inspect(data):
    header=struct.unpack_from('<8s6I',data)
    assert header[:5]==(b'TG3EMJ1\0',1,4009,9,48) and header[5:]==(32+4009*48,0)
    assert len(data)<16*1024*1024
    keys=[];offset=header[5]
    for i in range(4009):
        value=struct.unpack_from('<9IB3xII',data,32+i*48);length,start,size=value[9:]
        assert 0<length<=9 and not any(value[length:9]) and start==offset and 24<=size<=65536
        key=tuple(value[:length]);assert 0xfe0f not in key;keys.append(key)
        png=data[start:start+size];assert png[:8]==b'\x89PNG\r\n\x1a\n' and png[12:16]==b'IHDR' and struct.unpack_from('>II',png,16)==(72,72)
        cursor=8;ended=False
        while cursor<len(png):
            n=struct.unpack_from('>I',png,cursor)[0];chunk=png[cursor+4:cursor+8+n];crc=struct.unpack_from('>I',png,cursor+8+n)[0]
            assert zlib.crc32(chunk)&0xffffffff==crc
            cursor+=12+n
            if chunk[:4]==b'IEND':ended=True;break
        assert ended and cursor==len(png);offset+=size
    assert offset==len(data) and len(set(keys))==4009 and keys==sorted(keys,key=lambda k:(k[0],-len(k),k))
    return keys

def verify(root):
    data=(root/'assets/emoji-apple.pack').read_bytes();meta=json.loads((root/'assets/emoji-apple.meta.json').read_text())
    base=(root/'assets/twemoji-17.pack').read_bytes()
    assert hashlib.sha256(data).hexdigest()==meta['pack_sha256'] and len(data)==meta['pack_bytes']
    assert hashlib.sha256(base).hexdigest()==meta['base_sha256']
    keys=inspect(data);assert keys==inspect(base)
    payload=b''.join(bytes([len(k)])+b''.join(c.to_bytes(4,'little') for c in k) for k in keys)
    assert hashlib.sha256(payload).hexdigest()==meta['mapping_sha256']
    assert meta['apple_entries']+len(meta['fallback_entries'])==len(keys)
    print(f"Apple emoji verified: {len(keys)} mappings and PNG CRCs; {meta['apple_entries']} Apple images; {len(data)} bytes")
if __name__=='__main__':
    p=argparse.ArgumentParser();p.add_argument('--root',type=Path,default=Path(__file__).resolve().parents[1]);verify(p.parse_args().root)
