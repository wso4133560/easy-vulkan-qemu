"""Build an isolated QEMU for the fixed-function BAR test only. Never deploy it."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess

HERE = Path(__file__).resolve().parent
HASH = '982c53a8cde568f37810a996f594607eb207ac68860e5ee72d075b1b36dc556a'


def build(directory, out):
    source = directory.parent / 'hw/display/virtio-gpu-pci.c'
    if hashlib.sha256(source.read_bytes()).hexdigest() != HASH:
        raise ValueError('requires the tested QEMU source')
    if out == directory.parent or directory.parent in out.parents:
        raise ValueError('output must be outside the QEMU source tree')
    out.mkdir(parents=True, exist_ok=False)
    src = source.read_text(encoding='utf-8')
    start = 'static const Property virtio_gpu_pci_base_properties[]'
    point = '    virtio_pci_force_virtio_1(vpci_dev);'
    assert src.count(start) == src.count(point) == 1
    staged = out / 'virtio-gpu-pci.c'
    staged.write_text(src.replace(start, '#include "bar-test.inc"\n' + start).replace(
        point, '    test_install(g);\n' + point), encoding='utf-8')
    render = out / 'render.obj'
    subprocess.run(['cc', '-O2', '-Wall', '-c', str(HERE / 'bar-render.c'), '-o', render], check=True)
    relink(directory, staged, render, [HERE], out / 'evq-bar-test-only.exe')


def relink(directory, staged, render, includes, executable):
    """Replace one existing display unit in an isolated QEMU link, leaving Ninja intact."""
    out = staged.parent
    db = json.loads((directory / 'compile_commands.json').read_text(encoding='utf-8'))
    unit, = [u for u in db if u['file'] == '../hw/display/' + staged.name]
    if Path(unit['directory']).resolve() != directory:
        raise ValueError('wrong build directory')
    flags, _ = unit['command'].split(' -MD ', 1)
    gpu = (out / 'pci.obj').as_posix()
    quotes = ''.join(f' -iquote "{p.as_posix()}"' for p in includes)
    subprocess.run(flags + quotes + f' -c "{staged.as_posix()}" -o "{gpu}"',
                   cwd=directory, check=True)
    ninja = (directory / 'build.ninja').read_text(encoding='utf-8').splitlines()
    prefix = 'build qemu-system-x86_64.exe: c_LINKER_RSP '
    i, = [idx for idx, line in enumerate(ninja) if line.startswith(prefix)]
    objects = ninja[i][len(prefix):].split(' | ')[0]
    assert objects.count(unit['output']) == 1
    objects = objects.replace(unit['output'], f'"{gpu}" "{render.as_posix()}" -lvulkan-1')
    args = ninja[i + 1].strip()
    assert args.startswith('LINK_ARGS = ')
    exe = executable.as_posix()
    rsp = out / 'test.rsp'
    rsp.write_text(f'-o "{exe}" ' + objects + ' ' + args[12:].replace('$$', '$'), encoding='utf-8')
    subprocess.run(['cc', '-m64', '@' + str(rsp)], check=True, cwd=directory)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('build', type=Path)
    parser.add_argument('out', type=Path)
    args = parser.parse_args()
    build(args.build.resolve(), args.out.resolve())
