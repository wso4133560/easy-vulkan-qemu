#!/usr/bin/env python3
"""Check H.264 negotiation on a paused diskless QEMU, on a private Unix socket."""
import argparse
from contextlib import ExitStack
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from smoke import Screen


def select(client, *encodings):
    client.sock.sendall(struct.pack(">BBH" + "i" * len(encodings),
                                    2, 0, len(encodings), *encodings))


def keyframe(client):
    if client.read(4) != b"\x00\x00\x00\x01":
        raise ValueError("expected one framebuffer update rectangle")
    x, y, w, h, encoding = struct.unpack(">HHHHi", client.read(12))
    if (x, y, w, h, encoding) != (0, 0, client.w, client.h, 50):
        raise ValueError(f"unexpected geometry or encoding {(x,y,w,h,encoding)}")
    length, flags = struct.unpack(">II", client.read(8))
    if not 0 < length <= 16 * 1024 * 1024 or flags != 2:
        raise ValueError("expected payload and reset-all flag")
    data = client.read(length)
    nal = [unit[0] & 31 for unit in re.split(rb"\x00\x00\x00?\x01", data) if unit]
    if len(nal) < 3 or 7 not in nal or 8 not in nal or nal[-1] != 5 or nal.count(5) != 1:
        raise ValueError(f"not an independently decodable update: {nal}")
    return length


def check_tight(sock, stack, prefer_avc):
    # Only the first rectangle header matters for this negotiation check.
    # Do not guess at the compression method used for a solid black screen.
    viewer = Screen(sock, stack)
    order = (50, 7, 0) if prefer_avc else (7, 50, 0)
    select(viewer, *order)
    viewer.request()
    kind, _, count = struct.unpack(">BBH", viewer.read(4))
    x, y, w, h, enc = struct.unpack(">HHHHi", viewer.read(12))
    if kind or not count or enc != 7 or not w or not h or x + w > viewer.w or y + h > viewer.h:
        raise ValueError(f"Tight negotiation failed (encoding={enc})")


def run(args, enabled):
    with tempfile.TemporaryDirectory(prefix="evq-h264-") as tmp, ExitStack() as stack:
        sock = str(Path(tmp) / "vnc")
        cmd = [str(args.qemu.resolve()), "-S", "-nodefaults", "-no-user-config",
               "-machine", f"pc,accel={args.accel}", "-m", "64", "-display", "none",
               "-vga", "std", "-nic", "none", "-vnc",
               f"unix:{sock},evq-refresh=on,evq-h264={'on' if enabled else 'off'}"]
        if args.firmware:
            cmd += ["-L", str(args.firmware)]
        vm = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)

        def stop():
            vm.terminate()
            try:
                vm.wait(timeout=8)
            except subprocess.TimeoutExpired:
                vm.kill()
                vm.wait()
                raise

        stack.callback(stop)
        for _ in range(300):
            if vm.poll() is not None:
                raise RuntimeError("cannot launch diskless QEMU")
            if Path(sock).is_socket():
                break
            time.sleep(.02)
        raw = Screen(sock, stack)
        raw.request()
        reference = raw.frame()
        first, other = Screen(sock, stack), Screen(sock, stack)
        select(first, 50, 0)
        select(other, 0, 50)
        first.quiet(.15)
        first.request()
        other.request()
        hardware = enabled and not args.no_encoder
        sizes = []
        if hardware:
            sizes.append(keyframe(first))
        elif first.frame() != reference:
            raise ValueError("raw fallback changed pixels")
        if other.frame() != reference:
            raise ValueError("client encoding preference ignored")
        if hardware:
            select(other, 50, 0)
            other.request()
            sizes.append(keyframe(other))
            first.request()
            sizes.append(keyframe(first))
            select(first, 0)
            first.request()
            if first.frame() != reference:
                raise ValueError("failed to switch back to raw")
            select(first, 50, 0)
            first.request()
            sizes.append(keyframe(first))
        check_tight(sock, stack, False)
        if not hardware:
            check_tight(sock, stack, True)
        first.request(True)
        first.quiet(.3)
        raw.request()
        if raw.frame() != reference or vm.poll() is not None:
            raise ValueError("parallel raw viewer changed")
        print(f"enabled={enabled} hardware={hardware} keyframe_bytes={sizes} raw-ok tight-ok")
        return reference


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("qemu", type=Path)
    parser.add_argument("--firmware", type=Path)
    parser.add_argument("--accel", choices=("tcg", "kvm"), default="kvm")
    parser.add_argument("--no-encoder", action="store_true",
                        help="expect an enabled build in an environment without NVENC")
    options = parser.parse_args()
    if run(options, False) != run(options, True):
        raise SystemExit("raw source mismatch")

