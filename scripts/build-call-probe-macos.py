#!/usr/bin/env python3
# Builds only. Calling requires an explicit separate --call invocation.
from pathlib import Path
import concurrent.futures,subprocess,shlex,hashlib,sys
r=Path(__file__).resolve().parents[1];o=r/'build-host/live-call';o.mkdir(parents=True,exist_ok=True)
bash='ROOT='+shlex.quote(str(r))+'; source "$ROOT/scripts/host-common.sh"; printf "%s\\n" "${HOST_APPLICATION_SOURCES[@]}"'
sources=subprocess.check_output(['bash','-c',bash],text=True).splitlines()
sources=[str(r/'tools/live_call_device_macos.cpp') if p.endswith('/calls/call_device.cpp') else p for p in sources]+[str(r/'tools/probe-call.cpp')]
flags=['-std=c++17','-O2','-g','-Wall','-Wextra','-Wpedantic','-Werror','-Wno-deprecated-declarations','-DTG3DS_READ_LEDGER_TRACE=1','-DTVG_STATIC']
for inc in ['include','vendor/stb_image','vendor/libwebp/src','vendor/speexdsp/include','vendor/thorvg/inc']: flags+=['-I'+str(r/inc)]
flags+=shlex.split(subprocess.check_output(['pkg-config','--cflags','opus','openssl'],text=True))
headers=hashlib.sha256(b''.join(p.read_bytes() for p in sorted((r/'include').rglob('*')) if p.is_file())).hexdigest()
def compile_one(p):
 obj=o/(Path(p).stem+'.o');fingerprint=hashlib.sha256((str(flags)+headers).encode()+Path(p).read_bytes()).hexdigest();stamp=obj.with_suffix('.sha')
 if obj.exists() and stamp.exists() and stamp.read_text()==fingerprint:return str(obj)
 subprocess.run(['c++',*flags,'-c',p,'-o',str(obj)],check=True);stamp.write_text(fingerprint);return str(obj)
with concurrent.futures.ThreadPoolExecutor(max_workers=4) as ex:objects=list(ex.map(compile_one,sources))
libs=[str(r/'build-host/thorvg/libthorvg-minimal.a'),str(r/'build-host/libwebp/libwebpdecoder.a'),str(r/'build-host/speex-echo/libspeex-echo.a')]
libs+=shlex.split(subprocess.check_output(['pkg-config','--libs','opus','openssl'],text=True))+['-lz','-pthread','-framework','AudioToolbox']
subprocess.run(['c++',*objects,*libs,'-o',str(r/'build-host/probe-call-audio')],check=True)
print('Built live audio probe',flush=True)
