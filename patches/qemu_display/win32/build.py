"""Build a private Windows QEMU from the matching UCRT64 Ninja build.

Only the staged VNC units see the appended VncConnection field. Both users
of that type (vnc.c and vnc-jobs.c) must be recompiled together.
"""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
HASHES = {
    'vnc.c': '679c1f9ff6575e348f51bca805da4b59209329a778696cc8dbf10f37bb7ccd6f',
    'vnc.h': '447383d1768840607ff7a3c7971ef2aca9d89be27e5e8c06068043e8ab42c56c',
    'vnc-jobs.c': '4f387f2ddabf7f39435d53edb8df13acaf6a2c1ea78d3502b8f3475841e9f768',
}


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError('unexpected build or source layout: ' + old)
    return text.replace(old, new)


def stage(src, stage_dir):
    for file, expected in HASHES.items():
        raw = (src / 'ui' / file).read_bytes()
        if hashlib.sha256(raw).hexdigest() != expected:
            raise ValueError('unsupported QEMU source: ' + file)
        text = raw.decode().replace('\r\n', '\n')
        if file == 'vnc.h':
            text = replace_once(text, 'typedef struct VncConnection {',
                                '#include "evq_shared.h"\ntypedef struct VncConnection {')
            text = replace_once(text, '} VncConnection;', '    EvqMapping evq;\n} VncConnection;')
        elif file == 'vnc.c':
            text = replace_once(text, '    vnc_zlib_clear(&vc->worker);',
                                '    evq_mapping_close(&vc->evq);\n    vnc_zlib_clear(&vc->worker);')
            text = replace_once(text, '        case VNC_ENCODING_RAW:', '''        case EVQ_ENCODING_GPU:
        case EVQ_ENCODING_SHM:
            if (vs->write_pixels == vnc_write_pixels_copy) {
                vs->vnc_encoding = enc;
            }
            break;
        case VNC_ENCODING_RAW:''')
        else:
            text = replace_once(text, 'static int vnc_worker_thread_loop(',
                                '#include "evq_publish.inc"\n\nstatic int vnc_worker_thread_loop(')
            text = replace_once(text, '    vnc_lock_display(job->vs->vd);\n',
                                '''    vnc_lock_display(job->vs->vd);
    if (evq_publish(&vs, job, &vc->evq)) {
        n_rectangles = 1;
        goto encoded;
    }
''')
            text = replace_once(text, '    trace_vnc_job_nrects(', 'encoded:\n    trace_vnc_job_nrects(')
        (stage_dir / file).write_text(text, encoding='utf-8')


def build(src, build_dir, out):
    if out == build_dir or src in out.parents or out == src:
        raise ValueError('use an output directory outside the QEMU tree')
    out.mkdir(parents=True, exist_ok=False)
    stage_dir = out / 'stage'
    stage_dir.mkdir()
    stage(src, stage_dir)
    db = json.loads((build_dir / 'compile_commands.json').read_text(encoding='utf-8'))
    ninja = (build_dir / 'build.ninja').read_text(encoding='utf-8').splitlines()
    target = 'qemu-system-x86_64.exe'
    prefix = 'build ' + target + ': c_LINKER_RSP '
    index, = [i for i, line in enumerate(ninja) if line.startswith(prefix)]
    objects = ninja[index][len(prefix):].split(' | ')[0]
    libs = ninja[index + 1].strip()
    if not libs.startswith('LINK_ARGS = ') or '$' in objects:
        raise ValueError('unexpected linker rules')
    for file in ['vnc.c', 'vnc-jobs.c']:
        unit, = [u for u in db if u['file'] == '../ui/' + file]
        if Path(unit['directory']).resolve() != build_dir:
            raise ValueError('build database directory mismatch')
        args = unit['command'].split(' -MD ')[0]
        if args == unit['command']:
            raise ValueError('missing compiler dependency flags')
        obj = (stage_dir / (file + '.obj')).as_posix()
        command = (args + f' -iquote "{HERE.as_posix()}" -iquote "{(src / "ui").as_posix()}"'
                   + f' -c "{(stage_dir / file).as_posix()}" -o "{obj}"')
        subprocess.run(command, cwd=build_dir, check=True)
        objects = replace_once(objects, unit['output'], '"' + obj + '"')
    gpu = stage_dir / 'evq_texture.obj'
    subprocess.run(['g++', '-std=c++17', '-O2', '-c', str(HERE / 'evq_texture.cpp'),
                    '-o', str(gpu)], check=True)
    objects += ' "' + gpu.as_posix() + '" -ld3d11 -ldxgi -ldxguid -lstdc++'
    rsp = stage_dir / 'link.rsp'
    rsp.write_text(f'-o "{(out / target).as_posix()}" ' + objects + ' ' +
                   libs[len('LINK_ARGS = '):].replace('$$', '$'), encoding='utf-8')
    subprocess.run(['cc', '-m64', '@' + str(rsp)], cwd=build_dir, check=True)
    for file in [build_dir / 'qemu-img.exe', *build_dir.glob('*.dll')]:
        shutil.copy2(file, out / file.name)
    subprocess.run([str(out / target), '--version'], check=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ('source', 'build', 'output'):
        parser.add_argument(arg, type=Path)
    a = parser.parse_args()
    build(a.source.resolve(), a.build.resolve(), a.output.resolve())
