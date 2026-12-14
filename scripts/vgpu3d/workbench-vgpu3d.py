#!/usr/bin/env python3
"""Prepare driver media, check the Linux host, or launch a Windows Venus VM."""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import urllib.request


GUEST = Path(__file__).resolve().parents[2] / "guest" / "vgpu3d"


def copy_asset(asset, local, directory):
    source = local.open("rb") if local else urllib.request.urlopen(asset["url"], timeout=60)
    with source, (directory / asset["installer"]).open("wb") as target:
        digest = hashlib.sha256()
        for block in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(block)
            target.write(block)
    if digest.hexdigest() != asset["sha256"]:
        raise ValueError(f"{asset['installer']} SHA-256 differs from the pinned release.")


def media(args):
    release = json.loads((GUEST / "release.json").read_text(encoding="utf-8"))
    out = args.output.absolute()
    if os.path.lexists(out):
        raise ValueError(f"Output already exists: {out}")
    xorriso = shutil.which("xorriso")
    if not xorriso:
        raise ValueError("Install xorriso to create driver media.")
    with tempfile.TemporaryDirectory(dir=out.parent) as work:
        directory = Path(work) / "disc"
        directory.mkdir()
        for name in ("Driver.ps1", "Stage-Package.ps1", "Stage.cmd", "Install.cmd", "Check.cmd", "release.json"):
            shutil.copyfile(GUEST / name, directory / name)
        copy_asset(release, args.installer, directory)
        copy_asset(release["runtime"], args.runtime_installer, directory)
        copy_asset(release["package"], args.driver_package, directory)
        iso = Path(work) / "driver.iso"
        subprocess.run([xorriso, "-as", "mkisofs", "-quiet", "-J", "-R", "-V",
                        "VGPU3D", "-o", str(iso), str(directory)], check=True)
        os.link(iso, out)  # Atomic and never replaces another writer's media.
    print(f"{out}\nvgpu3d {release['version']} installer SHA-256 {release['sha256']}")


def runtime_command(args, *command):
    return ([args.runtime_wrapper] if args.runtime_wrapper else []) + list(command)


def probe(args, *command, help_heading=None):
    process = subprocess.run(runtime_command(args, *command), capture_output=True, text=True,
                             errors="replace", timeout=45, env=dict(os.environ, LC_ALL="C"))
    if help_heading:
        usage = process.stdout + process.stderr
        if process.returncode in (0, 1) and help_heading in usage.splitlines():
            return usage
        raise ValueError(f"{shlex.join(command)} did not report {help_heading}")
    if process.returncode:
        raise ValueError(f"{shlex.join(command)} exited {process.returncode}: "
                         f"{(process.stderr or process.stdout).strip()[-400:]}")
    return process.stdout


def check_features(args):
    version = next(iter(probe(args, args.qemu, "--version").splitlines()), "no version output")
    match = re.search(r"version (\d+)\.(\d+)", version)
    if not match or (not args.install_display and tuple(map(int, match.groups())) < (9, 2)):
        raise ValueError(f"QEMU 9.2 or later required. Found {version}")
    print(version)
    if not re.search(r"^\s*kvm\s*$", probe(args, args.qemu, "-accel", "help"), re.M):
        raise ValueError("QEMU lacks KVM support.")
    probe(args, args.qemu, "-vnc", "help", help_heading="vnc options:")
    if args.install_display:
        probe(args, args.qemu, "-device", "VGA,help")
        return
    help_text = probe(args, args.qemu, "-device", "virtio-vga-gl,help")
    for prop in ("blob", "hostmem", "venus"):
        if not re.search(rf"^\s*{prop}\s*=", help_text, re.MULTILINE):
            raise ValueError(f"virtio-vga-gl lacks {prop}. Install QEMU GL device modules and Venus support.")
    if not re.search(r"^\s*egl-headless\s*$", probe(args, args.qemu, "-display", "help"), re.M):
        raise ValueError("QEMU lacks egl-headless.")
    server_check = """
for p in "$1" /usr/libexec/virgl_render_server /usr/lib/virgl_render_server \
         /usr/lib/*/virgl_render_server /usr/lib/*/virgl/virgl_render_server \
         /usr/local/libexec/virgl_render_server; do
    if [ -f "$p" ] && [ -x "$p" ]; then printf '%s\\n' "$p"; exit 0; fi
done
echo 'virgl_render_server is missing. Install virglrenderer built with Venus.' >&2
exit 1"""
    print("Render server:", probe(args, "sh", "-c", server_check, "check",
                                  args.render_server or "").strip())


def gpu_name_for_node(info, major, minor):
    sections = re.split(r"^GPU\d+:\s*$", info, flags=re.M)[1:]
    for device in sections:
        def field(name):
            value = re.search(rf"^\s*{name}\s*=\s*(.+?)\s*$", device, re.M)
            return value.group(1) if value else ""
        if (field("hasRender"), field("renderMajor"), field("renderMinor")) != (
                "true", str(major), str(minor)):
            continue
        required = ("VK_EXT_external_memory_dma_buf", "VK_EXT_image_drm_format_modifier",
                    "VK_KHR_external_memory_fd")
        missing = [ext for ext in required if not re.search(rf"^\s*{ext}\s+:", device, re.M)]
        if field("timelineSemaphore") != "true":
            missing.append("timelineSemaphore")
        api = re.match(r"(\d+)\.(\d+)", field("apiVersion"))
        if not api or tuple(map(int, api.groups())) < (1, 1):
            missing.append("Vulkan >= 1.1")
        if missing:
            raise ValueError(f"{field('deviceName')} lacks {', '.join(missing)}")
        if not any(kind in field("deviceType") for kind in ("INTEGRATED_GPU", "DISCRETE_GPU", "VIRTUAL_GPU")):
            raise ValueError(f"Cannot confirm GPU device type: {field('deviceType')}")
        return field("deviceName")
    raise ValueError(f"vulkaninfo did not identify a hardware Vulkan device for DRM node "
                     f"{major}:{minor}. Check the selected ICD, node and DRM device properties.")


def check(args):
    check_features(args)
    devices = [Path("/dev/kvm")] if args.install_display else [Path("/dev/kvm"), args.render_node]
    for path in devices:
        if not path.is_char_device() or not os.access(path, os.R_OK | os.W_OK):
            raise ValueError(f"Need read/write access to character device {path}.")
    if args.install_display:
        print("Standard VGA installation display, VNC and KVM checks passed.")
        return
    dev = args.render_node.stat().st_rdev
    name = gpu_name_for_node(probe(args, args.vulkaninfo), os.major(dev), os.minor(dev))
    print(f"Vulkan device: {name} ({args.render_node})\nHost capability checks passed.")


def positive(value):
    number = int(value)
    if number <= 0:
        raise argparse.ArgumentTypeError("a positive integer is required")
    return number


def option_path(path):
    return str(path.absolute()).replace(",", ",,")


def launch_command(args):
    if not re.fullmatch(r"(q35|pc-q35-\d+\.\d+(?:\.\d+)?)", args.machine):
        raise ValueError("Use q35 or a QEMU pc-q35-VERSION machine type.")
    files = [args.disk, args.ovmf_code, args.ovmf_vars] + ([args.cdrom] if args.cdrom else [])
    seen = set()
    for path in files:
        if not path.is_file():
            raise ValueError(f"Missing file: {path}")
        identity = (path.stat().st_dev, path.stat().st_ino)
        if identity in seen:
            raise ValueError(f"Disk, firmware and media must be different files: {path}")
        seen.add(identity)
    for path in (args.disk, args.ovmf_vars):
        if not os.access(path, os.R_OK | os.W_OK):
            raise ValueError(f"This VM needs a private writable copy: {path}")
    ram = str(args.memory_mib)
    qmp = args.state_dir / "qmp.sock"
    vnc = args.state_dir / "vnc.sock"
    if args.serial_log:
        log = args.serial_log
        if log.resolve() in (qmp.resolve(), vnc.resolve()):
            raise ValueError("COM1 log must be separate from the console and control sockets.")
        if os.path.lexists(log) and (not log.is_file() or (log.stat().st_dev, log.stat().st_ino) in seen):
            raise ValueError("COM1 log must be a separate regular file.")
    for path in (qmp, vnc):
        if len(os.fsencode(path.absolute())) >= 108:
            raise ValueError(f"Linux UNIX socket path is too long: {path}. Use a shorter --state-dir.")
    cpu = "host,hv-time" if getattr(args, "hv_time", False) else "host"
    if getattr(args, "hv_stimer", False):
        # QEMU requires all three dependencies for synthetic timers.
        cpu = "host,hv-time,hv-vpindex,hv-synic,hv-stimer"
    args_list = [args.qemu, "-machine", args.machine + ",accel=kvm,memory-backend=ram",
                 "-object", f"memory-backend-memfd,id=ram,size={ram}M,share=on",
                 "-m", ram, "-cpu", cpu, "-smp", f"{args.cpus},sockets=1,cores={args.cpus},threads=1",
                 "-rtc", "base=localtime", "-drive",
                 "if=pflash,unit=0,format=raw,readonly=on,file=" + option_path(args.ovmf_code),
                 "-drive", "if=pflash,unit=1,format=raw,file=" + option_path(args.ovmf_vars),
                 "-drive", "if=ide,index=0,format=qcow2,file=" + option_path(args.disk)]
    if args.cdrom:
        args_list += ["-drive", "if=ide,index=2,media=cdrom,readonly=on,format=raw,file=" + option_path(args.cdrom)]
    args_list += ["-device", "qemu-xhci", "-device", "usb-tablet", "-nic", "none"]
    if args.install_display:
        args_list += ["-vga", "std", "-display", "none"]
    else:
        args_list += ["-vga", "none", "-device", "virtio-vga-gl,blob=true,hostmem=4G,venus=true",
                      "-display", "egl-headless,rendernode=" + option_path(args.render_node)]
    args_list += ["-vnc", "unix:" + option_path(vnc),
                  "-qmp", "unix:" + option_path(qmp) + ",server=on,wait=off", "-monitor", "none"]
    if args.serial_log:
        args_list += ["-chardev", "file,id=guestserial,append=on,path=" + option_path(args.serial_log),
                      "-serial", "chardev:guestserial"]
    return runtime_command(args, *args_list)


def nvidia_shader_cache(disk, create):
    """Use a per-image persistent directory visible to the VM's render server."""
    path = disk.absolute().with_name(f".{disk.name}.nvidia-cache")
    if create:
        path.mkdir(mode=0o700, exist_ok=True)
    if create or os.path.lexists(path):
        info = path.lstat()
        if (not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid()
                or stat.S_IMODE(info.st_mode) != 0o700 or not os.access(path, os.W_OK | os.X_OK)):
            raise ValueError(f"Expected a private shader cache directory with mode 0700: {path}")
    return {"__GL_SHADER_DISK_CACHE": "1", "__GL_SHADER_DISK_CACHE_PATH": str(path)}


def launch(args):
    command = launch_command(args)
    use_cache = getattr(args, "nvidia_shader_cache", False)
    if args.dry_run:
        if use_cache:
            cache = nvidia_shader_cache(args.disk, create=False)
            command = ["env", *(f"{k}={v}" for k, v in cache.items()), *command]
        print(shlex.join(command))
        return
    state = args.state_dir
    state.mkdir(mode=0o700, parents=True, exist_ok=True)
    st = state.lstat()
    if not stat.S_ISDIR(st.st_mode) or st.st_uid != os.getuid() or st.st_mode & 0o077:
        raise ValueError(f"Use a private --state-dir owned by the current user with mode 0700: {state}")
    # A directory lock survives interrupted starts without a stale PID file.
    fd = os.open(state, os.O_RDONLY | os.O_DIRECTORY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        for name in ("qmp.sock", "vnc.sock"):
            if os.path.lexists(state / name):
                raise ValueError(f"{state / name} already exists. Check for an active VM or use a new state directory.")
        print(f"VNC: {state.absolute() / 'vnc.sock'}\nQMP: {state.absolute() / 'qmp.sock'}", flush=True)
        env = None
        if use_cache:
            cache = nvidia_shader_cache(args.disk, create=True)
            env = {**os.environ, **cache}
            print(f"NVIDIA shader cache: {cache['__GL_SHADER_DISK_CACHE_PATH']}", flush=True)
        with subprocess.Popen(command, env=env) as vm:
            def forward(signum, _frame):
                vm.send_signal(signum)
            handlers = {sig: signal.signal(sig, forward) for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP)}
            try:
                status = vm.wait()
            finally:
                for sig, handler in handlers.items():
                    signal.signal(sig, handler)
        if status != 0:
            raise ValueError(f"QEMU exited with status {status}.")
    finally:
        os.close(fd)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    host = sub.add_parser("check", help="inspect QEMU, virglrenderer, KVM, and the selected hardware Vulkan device")
    vm = sub.add_parser("launch", help="launch the VM in the foreground")
    for cmd in (host, vm):
        cmd.add_argument("--qemu", default="qemu-system-x86_64", help="QEMU executable in the runtime")
        cmd.add_argument("--runtime-wrapper", help="optional executable taking COMMAND ARG..., e.g. run-in-runtime")
        cmd.add_argument("--render-node", type=Path, default=Path("/dev/dri/renderD128"))
        cmd.add_argument("--install-display", action="store_true",
                         help="use only standard VGA while staging the signed driver, then cold boot with Venus")
    host.add_argument("--vulkaninfo", default="vulkaninfo")
    host.add_argument("--render-server", help="additional installed render server location for the host check")
    for flag in ("disk", "ovmf-code", "ovmf-vars", "state-dir"):
        vm.add_argument("--" + flag, type=Path, required=True)
    vm.add_argument("--cdrom", type=Path)
    vm.add_argument("--serial-log", type=Path, help="append guest COM1 output to this separate file")
    vm.add_argument("--nvidia-shader-cache", action="store_true",
                    help="use a private persistent NVIDIA shader cache next to the VM disk")
    vm.add_argument("--hv-time", action="store_true",
                    help="expose the Hyper-V reference clock to the Windows guest (opt-in)")
    vm.add_argument("--hv-stimer", action="store_true",
                    help="opt in to Hyper-V synthetic timers including hv-time, hv-vpindex and hv-synic")
    vm.add_argument("--cpus", type=positive, default=4)
    vm.add_argument("--memory-mib", type=positive, default=8192)
    vm.add_argument("--machine", default="q35", help="q35 or an existing VM's pc-q35-VERSION machine")
    vm.add_argument("--dry-run", action="store_true")
    disc = sub.add_parser("media", help="make a read-only ISO with a verified upstream installer")
    disc.add_argument("--output", type=Path, required=True)
    disc.add_argument("--installer", type=Path, help="use a locally downloaded pinned .exe")
    disc.add_argument("--runtime-installer", type=Path, help="use a locally downloaded pinned LunarG installer")
    disc.add_argument("--driver-package", type=Path, help="use a locally downloaded pinned vgpu3d-m1.zip")
    args = parser.parse_args()
    {"check": check, "media": media, "launch": launch}[args.command](args)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print(f"vgpu3d: {error}", file=sys.stderr)
        sys.exit(1)
