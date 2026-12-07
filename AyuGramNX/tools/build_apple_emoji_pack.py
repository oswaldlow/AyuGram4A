#!/usr/bin/env python3
"""Build a local Apple artwork overlay using the pinned Unicode/Twemoji mapping.

Input is produced by export_apple_emoji.swift. Apple artwork retains its original
rights; this tool does not imply a redistribution grant from Apple.
"""
from pathlib import Path
import argparse, hashlib, io, json, re, struct, subprocess
from concurrent.futures import ThreadPoolExecutor
from PIL import Image
from build_color_emoji_atlas import parse_array, pica_rgba8, tiled_index, mapping_payload

def entries(path):
    data=path.read_bytes();count=struct.unpack_from('<I',data,12)[0];result=[]
    for i in range(count):
        v=struct.unpack_from('<9IB3xII',data,32+48*i)
        result.append((tuple(v[:v[9]]),data[v[10]:v[10]+v[11]]))
    return result

def normalized(source):
    image=Image.open(source).convert('RGBA')
    bounds=image.getchannel('A').point(lambda x:255 if x>8 else 0).getbbox()
    if not bounds:raise ValueError(f'Empty glyph: {source}')
    if bounds[0]==0 or bounds[1]==0 or bounds[2]==image.width or bounds[3]==image.height:
        raise ValueError(f'Clipped glyph: {source}')
    image=image.crop(bounds);image.thumbnail((70,70),Image.Resampling.LANCZOS)
    canvas=Image.new('RGBA',(72,72));canvas.alpha_composite(image,((72-image.width)//2,(72-image.height)//2))
    output=io.BytesIO();canvas.save(output,format='PNG')
    # Perceptual palette selection plus dithering avoids bands on large faces.
    return subprocess.run(['pngquant','--speed','1','--quality','0-100','--strip','-'],
                          input=output.getvalue(),stdout=subprocess.PIPE,check=True).stdout

def build(root,source):
    original=entries(root/'assets/twemoji-17.pack');converted=[];apple=[];fallback=[]
    def convert(entry):
        key,payload=entry;name='-'.join(f'{c:x}' for c in key);path=source/(name+'.png')
        return key, normalized(path) if path.is_file() else payload, name, path.is_file()
    with ThreadPoolExecutor(max_workers=4) as pool:
        for key,payload,name,is_apple in pool.map(convert,original):
            (apple if is_apple else fallback).append(name)
            converted.append((key,payload))
    offset=32+48*len(converted);index=bytearray();payloads=bytearray()
    for key,png in converted:
        index+=struct.pack('<9IB3xII',*(key+(0,)*(9-len(key))),len(key),offset,len(png))
        payloads+=png;offset+=len(png)
    packed=struct.pack('<8s6I',b'TG3EMJ1\0',1,len(converted),9,48,32+48*len(converted),0)+index+payloads
    assert len(packed)<16*1024*1024,'Pack exceeds the existing runtime memory/size bound'
    path=root/'assets/emoji-apple.pack';path.write_bytes(packed)
    font=Path('/System/Library/Fonts/Apple Color Emoji.ttc')
    metadata={'format':'tg3ds-apple-emoji-overlay-v1','font':'Apple Color Emoji','font_sha256':hashlib.sha256(font.read_bytes()).hexdigest(),
        'font_version':json.loads((source/'export.json').read_text())['version'],
        'artwork_rights':'Apple; local system-font export, no redistribution license asserted',
        'fallback':'Twemoji 17.0.2 / CC BY 4.0','base_sha256':hashlib.sha256((root/'assets/twemoji-17.pack').read_bytes()).hexdigest(),
        'entry_count':len(converted),'apple_entries':len(apple),'fallback_entries':fallback,'png_size':72,'palette_colors':256,
        'quantizer':'pngquant 3.0.3, speed 1, quality 0-100, default dithering',
        'mapping_sha256':hashlib.sha256(mapping_payload([key for key,_ in converted])).hexdigest(),
        'pack_bytes':len(packed),'pack_sha256':hashlib.sha256(packed).hexdigest()}
    (root/'assets/emoji-apple.meta.json').write_text(json.dumps(metadata,indent=2)+'\n')
    support=(root/'include/tg3ds/ui/emoji_support.hpp').read_text();keys=[(c,) for c in parse_array(support,'Modern')+parse_array(support,'Legacy')]
    for row in re.findall(r'\{\{([^}]+)\},\s*(\d+)U,\s*(\d+)U\}',(root/'include/tg3ds/ui/emoji_sequence_support.hpp').read_text()):
        key=tuple(int(x,16) for x in re.findall(r'0x([a-fA-F0-9]+)U',row[0])[:int(row[1])]);assert int(row[2])==len(keys);keys.append(key)
    lookup=dict(converted);pages=[Image.new('RGBA',(512,512)) for _ in range(2)];atlas_fallback=[]
    for i,key in enumerate(keys):
        if key in lookup:icon=Image.open(io.BytesIO(lookup[key])).convert('RGBA').resize((22,22),Image.Resampling.LANCZOS)
        else:
            # Standalone U+20E3 is an old fallback glyph, not a complete emoji.
            old=(root/f'assets/emoji-color-atlas-{i//441}.rgba8').read_bytes();x0=(i%441%21)*24+1;y0=(i%441//21)*24+1
            icon=Image.new('RGBA',(22,22));px=icon.load()
            for y in range(22):
                for x in range(22):
                    off=tiled_index(x0+x,y0+y)*4;a,b,g,r=old[off:off+4];px[x,y]=(r,g,b,a)
            atlas_fallback.append(key)
        pages[i//441].alpha_composite(icon,((i%441%21)*24+1,(i%441//21)*24+1))
    manifest=['format=tg3ds-color-emoji-atlas-v2','atlas_size=512','tile_size=24','entries_per_page=441','single_count=840','sequence_count=41','entry_count=881',
        'mapping_sha256='+hashlib.sha256(mapping_payload(keys)).hexdigest()]
    for i,page in enumerate(pages):
        data=pica_rgba8(page);(root/f'assets/emoji-color-atlas-{i}.rgba8').write_bytes(data);manifest.append(f'page_{i}_sha256='+hashlib.sha256(data).hexdigest())
    (root/'assets/emoji-color-atlas.meta').write_text('\n'.join(manifest)+'\n')
    print(f'Apple {len(apple)}/{len(converted)}; pack {len(packed)} bytes; fixed atlas 881 cells / 2 MiB; standalone fallback {atlas_fallback}')

if __name__=='__main__':
    p=argparse.ArgumentParser();p.add_argument('source',type=Path);p.add_argument('--root',type=Path,default=Path(__file__).resolve().parents[1]);a=p.parse_args();build(a.root,a.source)
