"""Build an isolated viogpu3d miniport source tree, including the test VM's display timing patches."""
import argparse
import hashlib
import json
from pathlib import Path
from shutil import copyfile
from subprocess import run

HERE = Path(__file__).resolve().parent
GPU = Path('src/kmd3d/viogpu/viogpu3d')


def digest(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('vgpu3d', type=Path)
    cli.add_argument('output', type=Path)
    args = cli.parse_args()
    manifest = json.loads((HERE/'sources.json').read_text())
    tree = args.output
    tree.mkdir(parents=True, exist_ok=False)
    for name, expected in manifest['input'].items():
        source = args.vgpu3d/name
        if digest(source) != expected:
            raise SystemExit(f'Unexpected {name}, expected vgpu3d revision {manifest["vgpu3d"]}')
        (tree/name).parent.mkdir(parents=True, exist_ok=True)
        copyfile(source, tree/name)
    for patch in ['phase-lock.patch', 'timing57.patch', 'consume.patch']:
        run(['patch','--fuzz=0','--batch','-p1','-i',str(HERE/patch)], cwd=tree, check=True)
    for h in [HERE/'phase57.h',HERE/'window_consumer.inc',HERE.parent/'triton/window_wire.h']:
        copyfile(h,tree/GPU/h.name)
    for name, expected in manifest['output'].items():
        if digest(tree/name) != expected:
            raise SystemExit('Patched source mismatch: '+name)


if __name__ == '__main__':
    main()
