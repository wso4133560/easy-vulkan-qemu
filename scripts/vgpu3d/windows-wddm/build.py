"""Build an isolated Windows WDDM diagnostics QEMU. Never overwrite an installed runtime."""
from pathlib import Path
import argparse
import hashlib
import importlib.util
import os
import subprocess
import tempfile
import urllib.request

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
CAP = HERE.parent / 'windows-capset'
VENUS = HERE.parent / 'windows-venus'
SOURCE_HASH = '6b5ae34bea06428eeba34fe16fa44cfa851fd61f4b25689abd7e25953f120cd7'


def module(path):
    spec = importlib.util.spec_from_file_location(path.stem, path)
    obj = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(obj)
    return obj


def build_media(out):
    """Fetch only the pinned headers. The AMF runtime comes from the installed driver."""
    prefix = 'https://raw.githubusercontent.com/GPUOpen-LibrariesAndSDKs/AMF/v1.4.36/amf/public/include/'
    headers = ROOT / 'temp/venus/amf'
    for line in (HERE / 'amf.sha256').read_text().splitlines():
        digest, name = line.split()
        path = headers / name
        if path.exists():
            raw = path.read_bytes()
        else:
            with urllib.request.urlopen(prefix + name, timeout=30) as response:
                raw = response.read()
        if hashlib.sha256(raw).hexdigest() != digest:
            raise ValueError('AMF header hash mismatch ' + name)
        if not path.exists():
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(raw)
    dll = out / 'evq-media.dll'
    subprocess.run(['g++', '-std=c++17', '-static', '-O2', '-shared', '-I', headers,
                    HERE / 'media.cpp', '-o', dll, '-ld3d11', '-ldxgi', '-ldxguid', '-lole32'], check=True)
    subprocess.run(['g++', '-std=c++17', '-static', '-O2', '-DEVQ_AMF_WORKER', '-I', headers,
                    HERE / 'amf-worker.cpp', '-o', out / 'evq-amf.exe',
                    '-ld3d11', '-ldxgi', '-ldxguid', '-lole32'], check=True)
    return dll


def build(directory, out):
    venus = module(VENUS / 'run.py')
    src = directory.parent / 'hw/display/virtio-gpu.c'
    venus.require(venus.sha(src) == SOURCE_HASH, 'QEMU source revision mismatch')
    venus.require(directory.parent not in out.parents, 'need isolated output')
    venus.CACHE.mkdir(exist_ok=True, parents=True)
    venus.prepare(out)
    text = src.read_text(encoding='utf-8')
    for key, replacement in [
        ('    g->ctrl_vq = virtio_get_queue(vdev, 0);',
         '    /* WDDM attaches a 64 MiB framebuffer in one 66-descriptor request. */\n'
         '    if (g == lab_device && (g_getenv("EVQ_LAB_DESKTOP_GATE") || g_getenv("EVQ_LAB_PRIMARY"))) {\n'
         '        virtio_del_queue(vdev, 0);\n'
         '        virtio_add_queue(vdev, 256, virtio_gpu_handle_ctrl_cb);\n'
         '    }\n'
         '    g->ctrl_vq = virtio_get_queue(vdev, 0);'),
        ('void virtio_gpu_simple_process_cmd(', '#include "wddm.inc"\n\nvoid virtio_gpu_simple_process_cmd('),
        ('    virtio_gpu_ctrl_hdr_bswap(&cmd->cmd_hdr);',
         '    virtio_gpu_ctrl_hdr_bswap(&cmd->cmd_hdr);\n    if (wddm_process(g, cmd)) { return; }'),
        ('    if (virtio_gpu_blob_enabled(g->parent_obj.conf)) {\n        if (!virtio_gpu_rutabaga_enabled',
         '    wddm_init(g);\n    if (virtio_gpu_blob_enabled(g->parent_obj.conf)) {\n        if (!virtio_gpu_rutabaga_enabled'),
        ('    QTAILQ_FOREACH_SAFE(res, &g->reslist, next, tmp) {',
         '    wddm_reset(g);\n    QTAILQ_FOREACH_SAFE(res, &g->reslist, next, tmp) {'),
        ('        resp->ctx_id = cmd->cmd_hdr.ctx_id;',
         '        resp->ctx_id = cmd->cmd_hdr.ctx_id;\n'
         '        if (cmd->cmd_hdr.flags & VIRTIO_GPU_FLAG_INFO_RING_IDX) {\n'
         '            resp->flags |= VIRTIO_GPU_FLAG_INFO_RING_IDX;\n'
         '            resp->ring_idx = cmd->cmd_hdr.ring_idx;\n        }')]:
        venus.require(text.count(key) == 1, 'staging mismatch ' + key)
        text = text.replace(key, replacement)
    staged = out / src.name
    staged.write_text(text, encoding='utf-8')
    headers = out / 'virglrenderer-1.3.0/src'
    obj = out / 'dispatch.obj'
    subprocess.run(['gcc', '-std=gnu11', '-O1', '-Wall', '-Werror', '-fno-strict-aliasing',
                    '-I', HERE, '-I', VENUS, '-I', headers, '-I', headers / 'venus/venus-protocol',
                    '-c', HERE / 'dispatch.c', '-o', obj], check=True)
    module(CAP / 'build_bar.py').relink(directory, staged, obj, [HERE, headers, src.parent],
                                       out / 'evq-wddm-lab.exe')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, default=Path('D:/code/qemu/build-windows-rutabaga'))
    args = parser.parse_args()
    os.environ['PATH'] = 'C:/msys64/ucrt64/bin;C:/msys64/usr/bin;' + os.environ['PATH']
    out = Path(tempfile.mkdtemp(prefix='wddm-', dir=ROOT / 'temp'))
    print(out, flush=True)
    build(args.build.resolve(), out)
