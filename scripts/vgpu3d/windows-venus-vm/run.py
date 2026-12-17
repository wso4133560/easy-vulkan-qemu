"""Disposable WHPX VM with the Mesa Venus producer in a freestanding x86 guest."""
import argparse
import csv
import importlib.util
import json
import os
from pathlib import Path
import re
import subprocess as sp
import tempfile

HERE = Path(__file__).resolve().parent
VENUS = HERE.parent / 'windows-venus'
CAP = HERE.parent / 'windows-capset'
ROOT = HERE.parents[2]
QEMU_UNIT_SHA = '4e519bc1f9c0a5f4ff354f55ad2fdbebc1fb4332663ce32e1eaf6f0635b47824'  # see build()
NAME = 'evq-venus-qemu-test.exe'


def load(path):
    spec = importlib.util.spec_from_file_location(path.stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


venus = load(VENUS / 'run.py')
cap = load(CAP / 'run.py')
require = venus.require


def build(out, directory):
    src = directory.parent / 'hw/display/virtio-gpu-rutabaga.c'
    require(venus.sha(src) == QEMU_UNIT_SHA, 'unexpected external QEMU source')
    require(directory.parent not in out.parents, 'use an isolated output directory')
    text = src.read_text(encoding='utf-8')
    for anchor, change in [
        ('static void\nvirtio_gpu_rutabaga_process_cmd(', '#include "transport.inc"\n\n'),
        ('    switch (cmd->cmd_hdr.type) {', '    if (evq_enabled && evq_process(g, cmd)) { return; }\n'),
        ('    if (!virtio_gpu_rutabaga_init(gpudev, errp)) {',
         '    if (g_strcmp0(g_getenv("EVQ_DISKLESS_VENUS"), "1") == 0) {\n'
         '        if (VIRTIO_GPU_RUTABAGA(gpudev)->capset_mask || evq_enabled) {\n'
         '            error_setg(errp, "EVQ requires a single GPU with no other backends");\n'
         '            goto fail;\n        }\n'
         '        evq_enabled = true;\n        num_capsets = 1;\n'
         '        fprintf(stderr, "EVQ standalone Venus (no gfxstream)\\n");\n'
         '        goto evq_ready;\n    }\n'),
        ('    bdev->conf.flags |= (1 << VIRTIO_GPU_FLAG_RUTABAGA_ENABLED);', 'evq_ready:\n')]:
        require(text.count(anchor) == 1, 'staging mismatch ' + anchor)
        text = text.replace(anchor, change + anchor)
    staged = out / src.name
    staged.write_text(text, encoding='utf-8')
    headers = out / 'virglrenderer-1.3.0/src'
    obj = out / 'render.obj'
    sp.run(['gcc', '-std=gnu11', '-O0', '-Wall', '-Werror', '-fno-strict-aliasing',
            '-I', HERE, '-I', VENUS, '-I', headers, '-I', headers / 'venus/venus-protocol',
            '-c', HERE / 'vm-renderer.c', '-o', obj], check=True)
    load(CAP / 'build_bar.py').relink(directory, staged, obj, [HERE, headers, src.parent], out / NAME)


def guest(out, headers, seconds):
    for name in ('assert.h', 'string.h', 'stdlib.h'):
        (out / name).write_text('#include "freestanding.h"\n', encoding='ascii')
    obj = out / 'guest.o'
    elf = out / 'guest.elf'
    sp.run(['clang', '--target=i386-none-elf', '-ffreestanding', '-mno-sse', '-mno-mmx',
            '-fno-stack-protector', '-fno-pic', '-O2', '-Wall', '-Werror', '-Wno-unused-function',
            '-DVK_USE_64_BIT_PTR_DEFINES=1', f'-DEVQ_SECONDS={seconds}',
            '-I', HERE, '-I', CAP, '-I', VENUS, '-I', out,
            '-isystem', headers / 'src/virtio/venus-protocol', '-I', headers / 'include',
            '-c', HERE / 'guest.c', '-o', obj], check=True)
    sp.run([*cap.compiler(), '-m', 'elf_i386', '-T', CAP / 'probe.ld', obj, '-o', elf], check=True)
    return elf


def launch(base, bios, seconds):
    out = base / ('repeat' if seconds else 'single')
    out.mkdir()
    kernel = guest(out, base / 'mesa-26.1.6', seconds)
    log = out / 'guest.txt'
    cmd = [base / NAME, '-name', 'EVQ-DISKLESS-VENUS', '-machine', 'q35', '-accel', 'whpx',
           '-m', '256', '-smp', '1', '-display', 'none', '-nic', 'none', '-monitor', 'none',
           '-serial', 'none', '-L', bios, '-vga', 'std', '-device',
           'virtio-gpu-rutabaga-pci,hostmem=512M', '-kernel', kernel,
           '-debugcon', 'file:' + str(log), '-device', 'isa-debug-exit,iobase=0xf4,iosize=4',
           '-no-reboot']
    sampler = None
    with (out / 'host.log').open('wb') as err:
        with sp.Popen(cmd, cwd=out, env=dict(os.environ, EVQ_DISKLESS_VENUS='1'),
                      creationflags=sp.CREATE_NO_WINDOW, stdout=err, stderr=sp.STDOUT) as vm:
            print('QEMU pid', vm.pid, out.name, flush=True)
            try:
                if seconds:
                    sampler = sp.Popen(['powershell.exe', '-NoProfile', '-File', VENUS / 'sample.ps1',
                                        str(vm.pid), out / 'gpu.csv'], creationflags=sp.CREATE_NO_WINDOW)
                code = vm.wait(timeout=60)
            finally:
                if vm.poll() is None:
                    vm.kill()
                    vm.wait()
                if sampler:
                    try:
                        sampler.wait(timeout=12)
                    except sp.TimeoutExpired:
                        sampler.kill()
                        sampler.wait()
    text = log.read_text(encoding='ascii') if log.exists() else ''
    host = (out / 'host.log').read_text(errors='replace')
    print(text[-850:])
    require(code == 1 and text.endswith('PASS\n'), f'guest failed {code}: {host[-800:]}')
    require('EVQ standalone Venus (no gfxstream)' in host, 'incorrect backend')
    fields = {k: int(v, 16) for k, v in re.findall(r'^(\w+)=0x([a-f0-9]+)$', text, re.M)}
    require(fields['id'] == fields['context_created'] == 4 and fields['venus_wire'] == 1,
            'incorrect GPU context')
    seed = fields['requested_pattern']
    require(seed == fields['guest_pattern'] and fields['guest_words'] == 2097152, 'guest mismatch')
    trace = out / 'wire.bin'
    count, submits = venus.audit(trace, seed)
    require(count == fields['commands'] and submits == fields['submits'], 'wire count mismatch')
    summary = (f'EVQ PASS submits={submits} pattern={seed:08x} venus_commands={count} '
               f'verified_words=2097152 ring_bytes={fields["ring_bytes"]}')
    require(summary in host and f'EVQ context destroyed fences={fields["ctrl_fences"]}' in host,
            'host/guest mismatch')
    require(fields['ctrl_fences'] == count + 15 and fields['wraps'] == fields['ring_bytes']//16384,
            'control fence or ring count mismatch')
    samples = {}
    if seconds:
        require(fields['wraps'] > 0 and submits > 1, 'no ring wrap')
        if sampler.returncode == 0:
            with (out / 'gpu.csv').open(encoding='utf-8-sig') as f:
                for row in csv.DictReader(f):
                    key = row['InstanceName'].lower()
                    require(key.startswith(f'pid_{vm.pid}_'), 'wrong GPU counter PID')
                    if float(row['Percent']) > 0:
                        samples.setdefault(key, []).append(float(row['Percent']))
        print('GPU:', samples or 'not observed')
    return dict(qemu_pid=vm.pid, kernel_sha256=venus.sha(kernel), command=list(map(str, cmd)),
                wire_sha256=venus.sha(trace), fields=fields, gpu_active_samples=samples)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, default=Path('D:/code/qemu/build-windows-rutabaga'))
    parser.add_argument('--runtime', type=Path, default=ROOT / 'out/QEMU-Workbench/runtime')
    parser.add_argument('--ucrt', type=Path, default=Path('C:/msys64/ucrt64'))
    parser.add_argument('--quick', action='store_true')
    args = parser.parse_args()
    directory = args.build.resolve()
    runtime = args.runtime.resolve()
    os.environ['PATH'] = os.pathsep.join([str(runtime), str(args.ucrt.resolve() / 'bin'),
                                          str(args.ucrt.resolve().parent / 'usr/bin'), os.environ['PATH']])
    venus.CACHE.mkdir(parents=True, exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix='vm-', dir=venus.CACHE))
    print('Evidence:', out, flush=True)
    installed = runtime / 'qemu-system-x86_64.exe'
    original = venus.sha(installed)
    venus.prepare(out)
    build(out, directory)
    bios = directory.parent / 'pc-bios'
    results = dict(runtime_sha256=original, test_sha256=venus.sha(out / NAME),
                   single=launch(out, bios, 0))
    if not args.quick:
        results['repeat'] = launch(out, bios, 15)
    require(venus.sha(installed) == original, 'deployed QEMU changed during test')
    (out / 'result.json').write_text(json.dumps(results, indent=2), encoding='utf-8')


if __name__ == '__main__':
    main()
