"""Windows x64 Venus command round trip with a real AMD device. No VM required."""

import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess as sp
import tarfile
import tempfile

HERE = Path(__file__).resolve().parent
TEMP = HERE.parents[2] / 'temp'
CACHE = TEMP / 'venus'
SOURCES = {
    'mesa.tar.xz': ('m/mesa/mesa_26.1.6.orig.tar.xz',
                    '5296b88a0f1e012e2cb9ada150a2bbadf728ca81e5a4fb2ab43c83a4d2158606',
                    ('mesa-26.1.6/src/virtio/venus-protocol/', 'mesa-26.1.6/include/vulkan/',
                     'mesa-26.1.6/include/vk_video/')),
    'virgl.tar.bz2': ('v/virglrenderer/virglrenderer_1.3.0.orig.tar.bz2',
                      '088040d130eaa0458a978fe7867fbfb1fcf1fdff52bf3b27a00658828bc4189f',
                      ('virglrenderer-1.3.0/src/venus/venus-protocol/', 'virglrenderer-1.3.0/src/venus_hw.h')),
}


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def sha(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def prepare(out):
    # Only use regular headers under the pinned protocol and Vulkan include trees.
    for name, (url, digest, prefixes) in SOURCES.items():
        archive = CACHE / name
        if not archive.exists():
            partial = out / (name + '.part')
            sp.run(['curl.exe', '-fsSL', '--retry', '2', '--max-time', '240',
                    'https://deb.debian.org/debian/pool/main/' + url, '-o', partial], check=True)
            require(sha(partial) == digest, 'unexpected download hash: ' + name)
            partial.rename(archive)
        require(sha(archive) == digest, 'unexpected cached archive hash: ' + name)
        with tarfile.open(archive, 'r|*') as tar:
            for item in tar:
                if item.isfile() and item.name.startswith(prefixes) and item.name.endswith('.h'):
                    dest = (out / item.name).resolve()
                    require(dest.is_relative_to(out), 'unexpected header path')
                    dest.parent.mkdir(exist_ok=True, parents=True)
                    with tar.extractfile(item) as src, dest.open('wb') as dst:
                        shutil.copyfileobj(src, dst)


def build(out):
    mesa = out / 'mesa-26.1.6'
    driver = mesa / 'src/virtio/venus-protocol'
    renderer = out / 'virglrenderer-1.3.0/src/venus/venus-protocol'
    common = ['gcc', '-std=gnu11', '-fno-strict-aliasing', '-Wall', '-Werror', '-I', HERE]
    client, server = out / 'evq-venus-client.exe', out / 'evq-venus-renderer.exe'
    sp.run([*common, '-O1', '-I', driver, '-I', mesa / 'include', HERE / 'client.c',
            '-o', client], check=True)
    sp.run([*common, '-O0', '-I', renderer, HERE / 'renderer.c', '-lvulkan-1',
            '-o', server], check=True)
    for exe in (client, server):
        imports = sp.check_output(['objdump', '-p', exe], text=True, errors='replace')
        dlls = re.findall(r'DLL Name: (.+)', imports)
        (out / (exe.stem + '.imports')).write_text('\n'.join(dlls), encoding='utf-8')
        require(('vulkan-1.dll' in imports.lower()) == (exe == server), 'wrong Vulkan linkage')
    return client, server


def audit(path, expected_pattern):
    """Cross-check framing, command/reply IDs and the actual serialized submit arguments."""
    counts = {}
    amd_ids = set()
    pending = 0
    total = 0
    with path.open('rb') as f:
        def payload(prefix):
            length, = struct.unpack('<I', prefix)
            require(length <= 65536 and length % 4 == 0, 'invalid packet length')
            data = f.read(length)
            require(len(data) == length, 'truncated packet')
            return data

        while prefix := f.read(4):
            req, reply = payload(prefix), payload(f.read(4))
            op, flags = struct.unpack_from('<II', req)
            require(flags == int(bool(reply)), 'missing/unexpected Venus reply')
            if reply:
                require(reply[:4] == req[:4], 'reply opcode mismatch')
            if op in (0, 2, 11, 18, 37, 39):
                require(reply[4:8] == bytes(4), 'non-success Vulkan result')
            if op == 6 and struct.unpack_from('<II', reply, 20) == (0x1002, 0x15bf):
                require(b'780M' in reply[40:296], 'unexpected adapter name')
                amd_ids.add(req[8:16])
            elif op == 11:
                require(req[8:16] in amd_ids, 'wrong physical device')
            elif op == 17:
                require(reply[12:] == struct.pack('<Q', 41), 'queue ID mismatch')
            elif op == 118:
                require(struct.unpack_from('<QQQQI', req, 8) ==
                        (45, 42, 0, 8 << 20, expected_pattern), 'unexpected fill')
            elif op == 18:
                require(not pending and struct.unpack_from('<QI', req, 8) == (41, 1)
                        and struct.unpack_from('<IQQ', req, 60) == (1, 1, 45)
                        and struct.unpack_from('<Q', req, 92)[0] == 46, 'unexpected submit')
                pending = 1
            elif op == 39:
                require(pending and struct.unpack_from('<Q', req, 28)[0] == 46, 'fence mismatch')
                pending = 0
            counts[op] = counts.get(op, 0) + 1
            total += 1
    require(not pending and all(counts.get(i) for i in (0, 2, 6, 7, 11, 17, 18, 39, 118, 126, 1)),
            'incomplete Venus trace')
    require(counts.get(37, 0) == counts[18] - 1, 'reset count mismatch')
    return total, counts[18]


def test(out, client, server, seconds, pattern):
    out.mkdir()
    sampler = None
    with (out / 'renderer.log').open('wb') as log, (out / 'client.log').open('wb') as client_log:
        with sp.Popen([server], cwd=out, stdin=sp.PIPE, stdout=sp.PIPE, stderr=log) as host:
            try:
                if seconds:
                    sampler = sp.Popen(['powershell.exe', '-NoProfile', '-File', HERE / 'sample.ps1',
                                        str(host.pid), out / 'gpu.csv'], creationflags=sp.CREATE_NO_WINDOW)
                guest = sp.Popen([client, str(seconds), f'{pattern:08x}'], cwd=out,
                                 stdin=host.stdout, stdout=host.stdin, stderr=client_log)
                host.stdout.close()
                host.stdin.close()
                try:
                    guest.wait(timeout=seconds + 30)
                    host.wait(timeout=10)
                finally:
                    if guest.poll() is None:
                        guest.kill()
                        guest.wait()
            finally:
                if host.poll() is None:
                    host.kill()
                    host.wait()
                if sampler:
                    try:
                        sampler.wait(timeout=12)
                    except sp.TimeoutExpired:
                        sampler.kill()
                        sampler.wait()
    require(host.returncode == guest.returncode == 0, f'process failure, see {out}')
    trace = out / 'wire.bin'
    commands, submits = audit(trace, pattern)
    expected = f'PASS submits={submits} pattern={pattern:08x} venus_commands={commands}'
    summary = (out / 'client.log').read_text()
    require(expected in summary and expected + ' verified_words=2097152' in
            (out / 'renderer.log').read_text(), 'trace disagrees with processes')
    print(summary, end='')
    samples = {}
    if sampler and sampler.returncode == 0:
        with (out / 'gpu.csv').open(encoding='utf-8-sig') as f:
            for row in csv.DictReader(f):
                key = row['InstanceName'].lower()
                require(key.startswith(f'pid_{host.pid}_'), 'incorrect GPU counter PID')
                if float(row['Percent']) > 0:
                    samples.setdefault(key, []).append(float(row['Percent']))
    if seconds:
        print('GPU activity:', samples or 'not observed')
    return dict(renderer_pid=host.pid, client_pid=guest.pid, submits=submits, commands=commands,
                verified_final_words=2097152, pattern=f'{pattern:08x}', wire_sha256=sha(trace),
                gpu_active_samples=samples, seconds=seconds, client=summary.splitlines())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--ucrt', type=Path, default=Path('C:/msys64/ucrt64'))
    parser.add_argument('--quick', action='store_true', help='single submission without GPU counters')
    args = parser.parse_args()
    os.environ['PATH'] = str(args.ucrt.resolve() / 'bin') + os.pathsep + os.environ['PATH']
    CACHE.mkdir(exist_ok=True, parents=True)
    out = Path(tempfile.mkdtemp(prefix='run-', dir=CACHE))
    print('Evidence:', out, flush=True)
    prepare(out)
    client, server = build(out)
    result = dict(sources=SOURCES, client_sha256=sha(client), renderer_sha256=sha(server),
                  single=test(out / 'single', client, server, 0, 0xbed51234))
    if not args.quick:
        result['repeat'] = test(out / 'repeat', client, server, 7, 0xa73c519d)
    (out / 'result.json').write_text(json.dumps(result, indent=2), encoding='utf-8')


if __name__ == '__main__':
    main()
