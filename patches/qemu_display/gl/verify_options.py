#!/usr/bin/env python3
"""Exercise the opt-in overlay combinations against a clean QEMU source."""
import argparse
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile

PREPARE = Path(__file__).resolve().parents[1] / 'prepare.py'


def check(root, dest, *args, error=None):
    cmd = [sys.executable, '-B', str(PREPARE), str(root), str(dest), *args]
    result = subprocess.run(cmd, text=True, capture_output=True)
    if error:
        if result.returncode != 2 or error not in result.stderr or dest.exists():
            raise RuntimeError(f'expected rejection of {args}: {result.stderr}')
        return None
    if result.returncode:
        raise RuntimeError(f'could not prepare {args}: {result.stderr}')
    return {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in dest.iterdir()}


def changed(a, b):
    if a.keys() != b.keys():
        raise RuntimeError('optional switch changed the file set')
    return {name for name in b if a[name] != b[name]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path)
    root = parser.parse_args().source.resolve()
    gl = ('--h264', '--flow', '--gl-texture')
    scan = (*gl, '--upload', '--scanout')
    with tempfile.TemporaryDirectory() as tmp:
        parent = Path(tmp)
        base = check(root, parent / 'base', *scan)
        early = check(root, parent / 'first', *scan, '--first-gl')
        check(root, parent / 'invalid', *gl, '--upload', '--first-gl',
              error='--first-gl requires --scanout')
        files = {'egl-headless.c', 'evq_egl.inc', 'evq_flow_rfb.inc', 'evq_gl.h',
                 'evq_vnc_gl.inc', 'vnc.c', 'vnc.h'}
        if changed(base, early) != files:
            raise RuntimeError('unexpected differences in first-frame build')
        check(root, parent / 'no-first', *scan, '--source-qp',
              error='--source-qp requires --first-gl')
        control = check(root, parent / 'source', *scan, '--first-gl', '--source-qp')
        affected = {'evq_async.inc', 'evq_flow_rfb.inc', 'evq_h264.h',
                    'evq_nvenc.c', 'evq_vnc_gl.inc', 'vnc.h'}
        if changed(early, control) != affected:
            raise RuntimeError('unexpected changes in source quality build')
        if check(root, parent / 'repeat', *scan) != base:
            raise RuntimeError('base output changed across runs')
    print('PASS reproducible overlay, switch isolation and rejection of incomplete builds')


if __name__ == '__main__':
    main()
