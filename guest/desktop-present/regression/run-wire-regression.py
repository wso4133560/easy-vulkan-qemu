#!/usr/bin/env python3
"""Replay desktop-present on a private headless Weston and Linux lavapipe."""
import argparse
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import time

HERE = Path(__file__).resolve().parent
SETUP = '''    if (std::getenv("DESKTOP_WIRE_TEST")) {
        Writer request;
        request.u32(remoting::kDesktopVersion);
        request.u32(remoting::desktop_slot_bytes(instance->readback.size()));
        std::vector<char> response;
        if (!instance->connection.round_trip(remoting::kOpenDesktop, request, &response)) {
            instance->connection.shutdown();
            delete instance;
            return VK_ERROR_INITIALIZATION_FAILED;
        }
    }
'''

def run(*args, **kwargs):
    return subprocess.run(list(map(str, args)), check=True, **kwargs)

def stop(process):
    if process is None or process.poll() is not None:
        return
    process.terminate()
    try:
        process.wait(timeout=2)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source', type=Path, help='fully patched Vulkan remoting source')
    parser.add_argument('server_build', type=Path, help='existing native Ninja build containing the renderer')
    parser.add_argument('work_root', type=Path, help='directory in which to create an isolated run')
    parser.add_argument('--weston-prefix', type=Path, required=True, help='Weston 9 prefix containing bin/weston')
    parser.add_argument('--icd', type=Path, default=Path('/usr/share/vulkan/icd.d/lvp_icd.x86_64.json'))
    args = parser.parse_args()
    native = args.server_build.resolve()
    source = args.source.resolve()
    args.work_root.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix='desktop-wire-', dir=args.work_root.resolve()))
    print(work, flush=True)
    probe = work / 'client-source'
    shutil.copytree(source, probe, ignore=shutil.ignore_patterns('.git'))
    icd = probe / 'client/icd.cpp'
    original = icd.read_text()
    anchor = '    for (uint32_t i = 0; i < pCreateInfo->enabledExtensionCount; ++i) {\n        instance->enabled_extensions'
    if original.count(anchor) != 1:
        raise RuntimeError('expected Linux ICD initialization point has changed')
    # Linux test adapter requests the Windows out-of-band opcode. Production
    # Linux server and the normal QueuePresent/QueueSubmit wire handlers are used.
    icd.write_text(original.replace('#include "entry_table.hpp"', '#include "entry_table.hpp"\n#include "../common/desktop_present.hpp"').replace(anchor, SETUP + anchor))
    client = work / 'client-build'
    run('cmake', '-S', probe, '-B', client, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release')
    run('cmake', '--build', client, '--target', 'vulkan_remoting_icd', '-j8')
    objects = native / 'CMakeFiles/vulkan_remoting_server.dir/server'
    run('c++', '-std=c++17', '-O2', '-pthread', '-I' + str(source), '-I' + str(native),
        HERE / 'wire-probe.cpp', objects / 'own_window.cpp.o', objects / 'own_window_input.cpp.o',
        native / 'libvulkan_remoting_wayland_proxy_server.a', native / 'libvulkan_remoting_wayland_wire.a',
        '-lwayland-client', '-lxkbcommon', '-lvulkan', '-o', work / 'wire-probe')
    run('c++', '-std=c++17', '-O2', '-fPIC', '-shared', HERE / 'second-queue-fixture.cpp',
        '-ldl', '-o', work / 'queue-fixture.so')
    bar = work / 'primary.bin'
    run('python3', HERE.parent / 'create-primary-bar.py', bar)
    runtime_dir = tempfile.TemporaryDirectory(prefix="evk-wl-", dir="/tmp")
    runtime = Path(runtime_dir.name)
    prefix = args.weston_prefix.resolve()
    lib = prefix / 'lib/x86_64-linux-gnu'
    backend = lib / 'libweston-9/headless-backend.so'
    shell = lib / 'weston/kiosk-shell.so'
    env = dict(os.environ, XDG_RUNTIME_DIR=str(runtime), WAYLAND_DISPLAY='desktop-wire',
               WESTON_DATA_DIR=str(prefix / 'share/weston'),
               WESTON_MODULE_MAP=f'headless-backend.so={backend};kiosk-shell.so={shell}',
               LD_LIBRARY_PATH=f'{lib}:{lib}/weston:' + os.environ.get('LD_LIBRARY_PATH', ''),
               VK_DRIVER_FILES=str(args.icd), VK_ICD_FILENAMES=str(args.icd),
               VK_REMOTING_IVSHMEM_FILE=str(bar), VK_REMOTING_IVSHMEM='1',
               VK_REMOTING_FORCE_OWN_WINDOW='1', VK_REMOTING_DESKTOP_STATS='1')
    with socket.socket() as reserve:
        reserve.bind(('127.0.0.1', 0))
        port = reserve.getsockname()[1]
    env['VK_REMOTING_PORT'] = str(port)
    weston = server = None
    with (work / 'weston.log').open('w') as display_log, (work / 'server.log').open('w') as server_log:
        try:
            weston = subprocess.Popen([prefix / 'bin/weston', f'--backend={backend}', '--use-pixman',
                f'--shell={shell}', '--socket=desktop-wire', '--no-config', '--idle-time=0',
                '--width=1920', '--height=1080'], env=env, stdout=display_log, stderr=subprocess.STDOUT)
            for _ in range(100):
                if (runtime / 'desktop-wire').is_socket():
                    break
                if weston.poll() is not None:
                    raise RuntimeError('Weston exited; see weston.log')
                time.sleep(.05)
            server = subprocess.Popen([native / 'vulkan_remoting_server', '--address', '127.0.0.1',
                '--port', str(port)], env=dict(env, LD_PRELOAD=str(work / 'queue-fixture.so')),
                stdout=server_log, stderr=subprocess.STDOUT)
            for _ in range(100):
                if 'server: listening on' in (work / 'server.log').read_text(errors='replace'):
                    break
                if server.poll() is not None:
                    raise RuntimeError('renderer exited; see server.log')
                time.sleep(.05)
            manifest = str(client / 'vulkan_remoting_icd.json')
            guest = dict(env, VK_DRIVER_FILES=manifest, VK_ICD_FILENAMES=manifest, DESKTOP_QUEUE_FIXTURE='1', DESKTOP_WIRE_TEST='1')
            with (work / 'probe.log').open('w') as log:
                for width, height in ((640,480), (1920,1080)):
                    run(work / 'wire-probe', width, height, env=guest, stdout=log, stderr=subprocess.STDOUT, timeout=30)
        finally:
            stop(server)
            stop(weston)
            runtime_dir.cleanup()
    evidence = (work / 'server.log').read_text()
    if evidence.count('DESKTOP_IDLE reclaimed=') != 2 or evidence.count('fixture queue B completed') != 2:
        raise RuntimeError('missing independent-queue or device-idle retirement evidence')
    print((work / 'probe.log').read_text())

if __name__ == '__main__':
    main()
