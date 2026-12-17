"""Local Windows WDDM test only. Boot a new overlay of the prepared standalone lab disk."""
import argparse
import io
import json
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import time

from build import HERE, ROOT, VENUS, build, build_media
import desktop

RUNTIME = ROOT / "out/QEMU-Workbench/runtime"
IMG = RUNTIME / "qemu-img.exe"
LAB = ROOT / "vm/windows-venus-test"
BASE = LAB / "wddm-standalone.qcow2"


def make_media(out):
    sys.path.append(str(ROOT / "temp/deps"))
    import pycdlib
    iso = pycdlib.PyCdlib()
    iso.new(vol_ident="EVQPROBE", interchange_level=3, joliet=3)
    for name in ("probe.cmd", "sync.cmd", "d3d.cmd", "scene.cmd"):
        script = (HERE / name).read_text().replace("\n", "\r\n").encode("ascii")
        iso.add_fp(io.BytesIO(script), len(script), iso_path=f"/{name.upper()};1", joliet_path=f"/{name}")
    sp.run(["gcc", "-static-libgcc", "-Wall", "-Werror", HERE / "sync-check.c", "-lvulkan-1",
            "-o", out / "sync.exe"], check=True)
    iso.add_file(str(out / "sync.exe"), iso_path="/SYNC.EXE;1", joliet_path="/sync.exe")
    sp.run(["gcc", "-static", "-Wall", "-Werror", HERE / "d3d-check.c", "-ld3d11", "-ldxgi",
            "-ldxguid", "-ld3dcompiler_47", "-o", out / "d3d.exe"], check=True)
    iso.add_file(str(out / "d3d.exe"), iso_path="/D3D.EXE;1", joliet_path="/d3d.exe")
    sp.run(["gcc", "-static", "-Wall", "-Werror", HERE / "scene.c", "-ld3d11", "-ldxgi",
            "-ldxguid", "-ld3dcompiler_47", "-o", out / "scene.exe"], check=True)
    iso.add_file(str(out / "scene.exe"), iso_path="/SCENE.EXE;1", joliet_path="/scene.exe")
    sp.run(["gcc", "-static", "-Wall", "-Werror", HERE / "resize.c", "-luser32",
            "-o", out / "resize.exe"], check=True)
    iso.add_file(str(out / "resize.exe"), iso_path="/RESIZE.EXE;1", joliet_path="/resize.exe")
    iso.write(str(out / "tools.iso"))
    iso.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=Path("D:/code/qemu/build-windows-rutabaga"))
    parser.add_argument("--prepare-only", action="store_true")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--present", action="store_true",
                        help="enable experimental DWM and capture the first scene.exe with AMD AMF")
    mode.add_argument("--desktop", action="store_true",
                      help="capture DWM during the interactive window test with QMP references")
    parser.add_argument("--test-import", action="store_true",
                        help="also run the AMD host semaphore test, including expected rejections")
    opt = parser.parse_args()
    os.environ["PATH"] = "C:/msys64/ucrt64/bin;C:/msys64/usr/bin;" + os.environ["PATH"]
    info = json.loads(sp.check_output([IMG, "info", "--output=json", BASE]))
    if info["format"] != "qcow2" or "backing-filename" in info or BASE.is_symlink():
        raise ValueError("expected standalone lab qcow2")
    out = Path(tempfile.mkdtemp(prefix="wddm-", dir=ROOT / "temp"))
    print(out, flush=True)
    make_media(out)
    if opt.present or opt.desktop:
        dll = build_media(out)
    build(opt.build.resolve(), out)
    if opt.test_import:
        headers = out / "virglrenderer-1.3.0/src"
        test = out / "test-import.exe"
        sp.run(["gcc", "-std=gnu11", "-O0", "-Wall", "-Werror", "-fno-strict-aliasing",
                "-I", HERE, "-I", VENUS, "-I", headers, "-I", headers / "venus/venus-protocol",
                HERE / "test-import.c", "-lvulkan-1", "-o", test], check=True)
        sp.run([test], check=True)
    if opt.prepare_only:
        return
    overlay = LAB / (out.name + ".qcow2")
    if overlay.exists():
        raise FileExistsError(overlay)
    sp.run([IMG, "create", "-f", "qcow2", "-F", "qcow2", "-b", BASE, overlay], check=True)
    # A second VGA creates an extended desktop. DWM's VirtIO display then
    # contains a different desktop from the emulator's primary console.
    gpu = "virtio-vga,hostmem=4G,xres=1024,yres=768" if opt.desktop else "virtio-gpu-pci,hostmem=4G"
    args = [out / "evq-wddm-lab.exe", "-name", "EVQ-WDDM-LAB", "-machine", "q35",
            "-accel", "whpx", "-cpu", "host", "-m", "4096", "-smp", "4", "-rtc", "base=localtime",
            "-display", "sdl", "-vga", "none" if opt.desktop else "std", "-device", gpu,
            "-device", "qemu-xhci", "-device", "usb-tablet", "-nic", "none", "-monitor", "none",
            "-drive", "file=" + str(overlay).replace(",", ",,") + ",if=ide,format=qcow2",
            "-drive", "file=tools.iso,media=cdrom,readonly=on", "-serial", "file:guest.serial",
            "-L", opt.build.resolve().parent / "pc-bios", "-boot", "order=c", "-no-reboot"]
    env = dict(os.environ, EVQ_WDDM_LAB="1", PATH=str(RUNTIME) + ";" + os.environ["PATH"])
    for key in ("EVQ_LAB_DWM", "EVQ_LAB_MEDIA", "EVQ_LAB_H264", "EVQ_LAB_DESKTOP_GATE",
                "EVQ_LAB_VIEW", "EVQ_LAB_PRIMARY"):
        env.pop(key, None)
    if opt.present or opt.desktop:
        name = "desktop.h264" if opt.desktop else "window.h264"
        env.update(EVQ_LAB_DWM="1", EVQ_LAB_MEDIA=str(dll), EVQ_LAB_H264=str(out / name))
    if opt.desktop:
        env["EVQ_LAB_DESKTOP_GATE"] = str(out / "desktop.record")
        args.extend(["-qmp", "stdio"])
    with (out / "host.log").open("wb") as log:
        proc = sp.Popen(args, cwd=out, env=env, stderr=log,
                        stdin=sp.PIPE if opt.desktop else None, stdout=sp.PIPE if opt.desktop else log)
        (out / "qemu.pid").write_text(str(proc.pid))
        if opt.desktop:
            print(r"After login run E:\scene.cmd window once. Wait for capture to close, then shut down.", flush=True)
            monitor = desktop.Monitor(proc.stdout, proc.stdin)
            desktop.record(out, proc.pid, monitor, lambda: proc.poll() is None)
            sys.exit(proc.wait())
        print(r"Run E:\scene.cmd window then E:\scene.cmd share and shut down." if opt.present else
              r"Run E:\sync.cmd, E:\probe.cmd and E:\d3d.cmd --draw-repeat in the test desktop, then shut down.", flush=True)
        seen = draws = 0
        offset = 0
        while proc.poll() is None:
            if opt.present:
                movie = out / "window.h264"
                if movie.exists() and movie.stat().st_size and not (out / "window.csv").exists():
                    sp.run(["powershell.exe", "-NoProfile", "-File", HERE.parent / "windows-venus/sample.ps1",
                            "-RendererId", str(proc.pid), "-OutputPath", out / "window.csv", "-Samples", "9"], check=True)
                time.sleep(0.2)
                continue
            serial = out / "guest.serial"
            data = serial.read_bytes() if serial.exists() else b""
            count = data.count(b"USER_PROBE")
            repeat = data.count(b"DRAW_REPEAT")
            if repeat > draws:
                with (out / "host.log").open("rb") as trace:
                    trace.seek(offset)
                    if b" vkCmdDraw\n" in trace.read().replace(b"\r\n", b"\n"):
                        draws = repeat
                        sp.run(["powershell.exe", "-NoProfile", "-File", HERE.parent / "windows-venus/sample.ps1",
                                "-RendererId", str(proc.pid), "-OutputPath", out / f"draw-{draws}.csv"])
                if data.count(b"D3D_RESULT=") == data.count(b"D3D_PROBE"):
                    draws = repeat
            else:
                offset = max(0, (out / "host.log").stat().st_size - 128)
            if count > seen:
                seen = count
                time.sleep(3)
                sp.run(["powershell.exe", "-NoProfile", "-File", HERE.parent / "windows-venus/sample.ps1",
                        "-RendererId", str(proc.pid), "-OutputPath", out / f"gpu-{seen}.csv"])
            time.sleep(0.5)
        sys.exit(proc.returncode)


if __name__ == "__main__":
    main()
