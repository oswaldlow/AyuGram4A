"""Package only the isolated AAhead Banner Test title, then read it back."""
import argparse,hashlib,json,struct,subprocess
from pathlib import Path
from inspect_cgfx import load

HERE=Path(__file__).resolve().parent
ROOT=HERE.parents[1]
OUT=HERE/'output'


def sha(path):return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def content_offset(data):
    header,_,_,cert,ticket,tmdlen=struct.unpack_from('<IHHIII',data)
    align=lambda n:(n+63)&~63
    offset=align(header)+align(cert)+align(ticket)+align(tmdlen)
    assert data[offset+0x100:offset+0x104]==b'NCCH'
    return offset


def romfs_bytes(data):
    offset=content_offset(data)
    start,size=struct.unpack_from('<II',data,offset+0x1b0)
    return data[offset+start*0x200:offset+(start+size)*0x200]


def main():
    ap=argparse.ArgumentParser()
    ap.add_argument('--elf',type=Path,default=ROOT/'build-ui/preprod-audit-2026-09-08/symbols/Telegram-3DS.elf')
    ap.add_argument('--source-cia',type=Path,default=ROOT/'build-ui/preprod-audit-2026-09-08/native/Telegram-3DS.cia')
    args=ap.parse_args()
    assert args.elf.is_file()
    original=args.source_cia.read_bytes()
    romfs=romfs_bytes(original)
    assert romfs[:4]==b'IVFC' and len(romfs)>10*1024*1024
    sys_path=str(ROOT/'tools')
    import sys
    sys.path.insert(0,sys_path)
    from verify_cia_resources import REQUIRED_RESOURCES
    for name in REQUIRED_RESOURCES:
        assert name.encode('utf-16-le') in romfs,f'Source CIA missing {name}'
    work=OUT/'.package-input';work.mkdir(exist_ok=True)
    romfs_bin=work/'romfs.bin';romfs_bin.write_bytes(romfs)
    cgfx=OUT/'AAhead-banner3d.cgfx';bnr=OUT/'AAhead-banner3d.bnr'
    cia=work/'AAhead-Banner-Test.pending.cia';icon=OUT/'AAhead-Banner-Test.icn'
    bt=ROOT/'.build-tools/cia/bannertool-1.2.2/mac-x86_64/bannertool'
    makerom=ROOT/'.build-tools/cia/makerom-0.18.4/makerom'
    run=lambda command:subprocess.run([str(s) for s in command],check=True)
    assert '0.18.4' in str(makerom)
    run([bt,'makebanner','-ci',cgfx,'-a',ROOT/'resources/banner.wav','-o',bnr])
    assert load(cgfx)['report']['sha256']==load(bnr)['report']['sha256']
    run([bt,'makesmdh','-s','AAhead Banner Test','-l','Unofficial Telegram client for Nintendo 3DS',
         '-p','AAhead','-i',ROOT/'resources/icon.png','-f','visible,nosavebackups,new3ds','-o',icon])
    run([makerom,'-f','cia','-o',cia,'-DAPP_ENCRYPTED=false','-rsf',ROOT/'resources/Telegram-3DS.rsf',
        '-target','t','-exefslogo','-elf',args.elf,'-icon',icon,'-banner',bnr,'-romfs',romfs_bin,
        '-DAPP_TITLE=AAhead Banner Test','-DAPP_PRODUCT_CODE=CTR-N-AAUB',
        '-DAPP_UNIQUE_ID=0x7E1E8',f'-DAPP_ROMFS={ROOT/"romfs"}',
        '-DAPP_SYSTEM_MODE_EXT=124MB','-DAPP_TITLE_VERSION=16','-ver','16'])
    data=cia.read_bytes();align=lambda n:(n+63)&~63
    header,_,_,cert,ticket,tmdlen=struct.unpack_from('<IHHIII',data)
    tmdoff=align(header)+align(cert)+align(ticket)
    tmd=data[tmdoff:tmdoff+tmdlen]
    siglen={0x10000:0x200,0x10001:0x100,0x10002:0x3c,0x10003:0x200,0x10004:0x100,0x10005:0x3c}[struct.unpack_from('>I',tmd)[0]]
    body=align(4+siglen)
    title=struct.unpack_from('>Q',tmd,body+0x4c)[0]
    version=struct.unpack_from('>H',tmd,body+0x9c)[0]
    assert title==0x0004000007E1E800,hex(title)
    assert version==16,version
    contentoff=tmdoff+align(tmdlen)
    assert data[contentoff+0x100:contentoff+0x104]==b'NCCH'
    exefsoff=contentoff+0x200*struct.unpack_from('<I',data,contentoff+0x1a0)[0]
    entries={}
    for i in range(10):
        name,offset,size=struct.unpack_from('<8sII',data,exefsoff+i*16)
        if size:entries[name.rstrip(b'\0').decode()]=(offset,size,i)
    offset,size,index=entries['banner']
    packed=data[exefsoff+0x200+offset:exefsoff+0x200+offset+size]
    assert packed==bnr.read_bytes(),'CIA does not contain the final BNR'
    assert hashlib.sha256(packed).digest()==data[exefsoff+0xc0+(9-index)*32:exefsoff+0xc0+(10-index)*32]
    extracted=OUT/'from-cia.bnr';extracted.write_bytes(packed)
    report=load(extracted)['report']
    assert report['sha256']==sha(cgfx)
    assert romfs_bytes(data)==romfs,'Packaged RomFS differs from the audited source CIA'
    report.update(title_id=f'{title:016X}',version='0.1.0',cia_sha256=sha(cia),
                  bnr_sha256=sha(bnr),elf=str(args.elf),elf_sha256=sha(args.elf),
                  source_cia=str(args.source_cia),source_cia_sha256=sha(args.source_cia),
                  romfs_sha256=hashlib.sha256(romfs).hexdigest(),
                  hardware_acceptance='pending; no install performed')
    cia.replace(OUT/'AAhead-Banner-Test.cia')
    (OUT/'package-report.json').write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps({k:report[k] for k in ['title_id','version','cgfx_bytes','cia_sha256']},indent=2))


if __name__=='__main__':main()
