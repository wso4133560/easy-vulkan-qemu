"""Run the actual prepared KMD CPU copy and ticket logic with a fake clock."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys

HERE=Path(__file__).resolve().parent
MINIPORT=Path('src/kmd3d/viogpu/viogpu3d')


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('kmd',type=Path)
    parser.add_argument('out',type=Path)
    parser.add_argument('--cxx',default='g++')
    args=parser.parse_args()
    manifest=HERE.parent/'guest/window_present/sources.json'
    hashes=json.loads(manifest.read_text(encoding='utf-8'))['output']
    sources=[args.kmd/MINIPORT/'viogpu_allocation.cpp',
             HERE.parent/'guest/window_present/window_consumer.inc',
             HERE.parent/'guest/triton/window_wire.h']
    for path in sources:
        if hashlib.sha256(path.read_bytes()).hexdigest()!=hashes[(MINIPORT/path.name).as_posix()]:
            raise SystemExit('Source mismatch: '+str(path))
    source=sources[0].read_text(encoding='utf-8')
    start=source.index('BOOLEAN VioGpuAllocation::CanCpuBltTo(')
    stop=source.index('VOID VioGpuAllocation::CreateBlob(',start)
    out=args.out.resolve()
    out.mkdir(parents=True,exist_ok=False)
    (out/'window_cpu_blt.inc').write_text(source[start:stop],encoding='utf-8')
    exe=out/('window_copy.exe' if sys.platform=='win32' else 'window_copy')
    subprocess.run([args.cxx,'-std=c++17','-Wall','-Wextra','-Werror','-O2',
                    '-DEVQ_REAL_BLT','-I',str(out),str(HERE/'window_consumer.cpp'),
                    '-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True,timeout=10)


if __name__=='__main__':
    main()
