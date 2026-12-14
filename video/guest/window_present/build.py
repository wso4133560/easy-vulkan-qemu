"""Cross-build the private KMD snapshot on Windows using clang-cl and Microsoft LINK."""
from pathlib import Path
from concurrent.futures import ThreadPoolExecutor
import os
import shutil
import subprocess
import sys

d = Path(sys.argv[1]).resolve()
src = d / 'kmd/src/kmd3d'
kit = Path(os.environ['ProgramFiles(x86)']) / 'Windows Kits/10/Include/10.0.26100.0'
msvc = Path(os.environ['ProgramFiles']) / 'Microsoft Visual Studio/2022/Community/VC/Tools/MSVC/14.44.35207'
wdk = Path(os.environ['EVQ_WDK_ROOT'])
km = wdk/'Include/10.0.26100.0/km'
dest = d / 'kmd-compiled'
dest.mkdir(exist_ok=False)
common = src/'viogpu/common'
gpu = src/'viogpu/viogpu3d'
dirs = [d/'kmd/build/stubs',common,src/'viogpu/shared',gpu,src/'VirtIO',src/'VirtIO/windows',
        src/'VirtIO/linux',src,d/'kmd/src/include',wdk/'Include/10.0.26100.0/shared',km,
        km/'crt',kit/'shared',kit/'um',msvc/'include',kit/'ucrt']
defs = ['NTDDI_VERSION=0x0A00000C','_WIN32_WINNT=0x0A00','POOL_NX_OPTIN=1','WINNT=1','NT_UP=1','VIOGPU_3D=1','_KERNEL_MODE=1','_AMD64_','AMD64','NDEBUG','DBG=0']
cl = [shutil.which('clang-cl'),'--target=x86_64-pc-windows-msvc19.33','-Wno-everything','-Wno-error=incompatible-function-pointer-types','/c','/kernel','/O2','/Z7','/GS-','/Zc:wchar_t','/Gy',
      *('/D'+s for s in defs),*(part for p in dirs for part in ['-imsvc',str(p)])]
sources = sorted((src/'VirtIO').glob('*.c')) + sorted((src/'VirtIO/windows').glob('*.c'))
sources += [common/(s+'.cpp') for s in ('edid','viogpu_idr','viogpu_pci','viogpu_pnp_fixup','viogpu_queue','baseobj','bitops')]
sources += [gpu/(s+'.cpp') for s in ('driver','viogpu_command','viogpu_device','viogpu_allocation','viogpu_adapter','viogpu_vidpn')]
sources += [d/'kmd/build/kshim.c']
def compile_one(path):
    obj = dest / (path.name + '.obj')
    cmd = cl + [str(path), '/Fo'+str(obj)]
    ret = subprocess.run(cmd,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
    (dest / (path.name+'.log')).write_bytes(ret.stdout)
    if ret.returncode:
        print(ret.stdout.decode(errors='replace')[-2200:])
        raise RuntimeError(str(path))
    return obj
with ThreadPoolExecutor(6) as pool:
    objs = list(pool.map(compile_one,sources))
link = msvc/'bin/Hostx64/x64/link.exe'
subprocess.run([link,'/nologo','/driver','/subsystem:native,10.0','/entry:DriverEntry','/nodefaultlib','/machine:x64',
    '/debug','/pdb:'+str(dest/'viogpu3d.pdb'),'/section:INIT,erd','/section:.text,erp','/section:.rdata,rp',
    '/section:.data,rwp','/section:.pdata,rp','/opt:ref','/opt:icf','/align:4096','/base:0x10000','/release',
    '/out:'+str(dest/'viogpu3d.sys'),*objs,'/libpath:'+str(wdk/'Lib/10.0.26100.0/km/x64'),
    'ntoskrnl.lib','hal.lib','wmilib.lib','displib.lib','wdmsec.lib','bufferoverflowfastfailk.lib'],check=True)
