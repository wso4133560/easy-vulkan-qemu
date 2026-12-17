"""Repeat the Windows WHPX/VirtIO capability experiment. No installed VM or VM disk is used."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
PCI = 'virtio-gpu-rutabaga-pci,gfxstream-vulkan=on,wsi=surfaceless,hostmem=512M'
DEVICES = {
    'vga-2d': ('none', 'virtio-vga'),
    'rutabaga-secondary': ('std', PCI),
    'rutabaga-primary': ('none', 'virtio-vga-rutabaga,gfxstream-vulkan=on,wsi=surfaceless,hostmem=4G,blob=true'),
}


def compiler():
    if shutil.which('ld.lld'):
        return ['ld.lld']
    rust = Path.home() / '.rustup/toolchains/stable-x86_64-pc-windows-msvc/lib/rustlib/x86_64-pc-windows-msvc/bin/rust-lld.exe'
    if rust.is_file():
        return [str(rust), '-flavor', 'gnu']
    raise RuntimeError('install LLVM lld or the Rust stable x86_64 MSVC toolchain')


def guest(out, frames=0):
    name = 'render' if frames else 'query'
    obj, elf = out / (name + '.o'), out / (name + '.elf')
    extra = [f'-DEVQ_BAR_FRAMES={frames}'] if frames else []
    subprocess.run(['clang', '--target=i386-none-elf', '-O2', '-ffreestanding', '-mno-sse',
                    '-mno-mmx', '-fno-stack-protector', '-fno-pic', '-Wall', '-Wextra',
                    '-Werror', *extra, '-c', HERE / 'probe.c', '-o', obj], check=True)
    subprocess.run([*compiler(), '-m', 'elf_i386', '-T', HERE / 'probe.ld', obj, '-o', elf], check=True)
    return elf


def run_guest(out, exe, bios, kernel, name, vga, device, frames=0):
    log = out / (name + '.txt')
    cmd = [exe, '-name', 'EVQ-CAPSET-TEST', '-machine', 'q35', '-accel', 'whpx', '-m', '256',
           '-smp', '1', '-display', 'none', '-nic', 'none', '-monitor', 'none', '-serial', 'none',
           '-L', bios, '-vga', vga, '-device', device, '-kernel', kernel,
           '-debugcon', 'file:' + str(log), '-device', 'isa-debug-exit,iobase=0xf4,iosize=4',
           '-no-reboot']
    err = out / (name + '.err')
    sampler = None
    with err.open('wb') as stream:
        with subprocess.Popen(cmd, stdout=stream, stderr=subprocess.STDOUT,
                              creationflags=subprocess.CREATE_NO_WINDOW) as vm:
            print(name, 'pid', vm.pid, flush=True)
            try:
                if frames >= 4096:
                    sampler = subprocess.Popen(['powershell.exe', '-NoProfile', '-File',
                        HERE / 'sample.ps1', str(vm.pid), out / 'gpu.csv'],
                        creationflags=subprocess.CREATE_NO_WINDOW)
                code = vm.wait(timeout=90)
            finally:
                if vm.poll() is None:
                    vm.kill()
                    vm.wait()
                if sampler:
                    try:
                        sampler.wait(timeout=15)
                    except subprocess.TimeoutExpired:
                        sampler.kill()
                        sampler.wait()
    text = log.read_text(encoding='ascii') if log.exists() else ''
    # isa-debug-exit encodes guest result 0 as process exit code 1.
    if code != 1 or not text.endswith('PASS\n'):
        raise RuntimeError(f'{name} failed ({code}), see {err} and {log}')
    values = {}
    for key, value in re.findall(r'^(\w+)=0x([0-9a-f]+)$', text, re.M):
        values.setdefault(key, []).append(int(value, 16))
    ids = values.get('id', [])
    if len(ids) != values['capsets'][0]:
        raise RuntimeError('incomplete capset response')
    if frames and values.get('verified_frames') != [frames]:
        raise RuntimeError('incomplete pixel verification')
    result = {'pid': vm.pid, 'qemu_sha256': hashlib.sha256(exe.read_bytes()).hexdigest(),
              'device': device, 'vga': vga, 'guest': values, 'venus_advertised': 4 in ids,
              'renderer': [l.split('info: ')[-1] for l in err.read_text(errors='replace').splitlines()
                           if 'Selecting Vulkan device:' in l or l.startswith('BAR test ')]}
    if frames and not any('BAR test imported=' in l for l in result['renderer']):
        raise RuntimeError('missing Vulkan host import evidence')
    if sampler:
        result['gpu_sampling_ok'] = sampler.returncode == 0 and (out / 'gpu.csv').exists()
    print('  capsets:', ids, 'context:', values.get('context_created', []),
          'verified_frames:', values.get('verified_frames', []), flush=True)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--runtime', type=Path, default=ROOT / 'out/QEMU-Workbench/runtime')
    parser.add_argument('--bios', type=Path, default=Path('D:/code/qemu/pc-bios'))
    parser.add_argument('--bar-build', type=Path, help='matching UCRT64 QEMU build for isolated BAR experiment')
    parser.add_argument('--frames', type=int, default=4096)
    args = parser.parse_args()
    if os.name != 'nt' or not 1 <= args.frames <= 16384:
        parser.error('use Windows and 1..16384 frames')
    runtime = args.runtime.resolve()
    exe = runtime / 'qemu-system-x86_64.exe'
    os.environ['PATH'] = str(runtime) + os.pathsep + os.environ['PATH']
    (ROOT / 'temp').mkdir(exist_ok=True)
    out = Path(tempfile.mkdtemp(prefix='win-vgpu-', dir=ROOT / 'temp'))
    print('evidence:', out, flush=True)
    results = {}
    kernel = guest(out)
    for name, (vga, device) in DEVICES.items():
        results[name] = run_guest(out, exe, args.bios, kernel, name, vga, device)
    if args.bar_build:
        from build_bar import build
        build(args.bar_build.resolve(), out / 'isolated')
        test = out / 'isolated/evq-bar-test-only.exe'
        results['private-bar'] = run_guest(out, test, args.bios, guest(out, args.frames),
                                           'private-bar', 'std', PCI, args.frames)
    (out / 'result.json').write_text(json.dumps(results, indent=2), encoding='utf-8')


if __name__ == '__main__':
    main()
