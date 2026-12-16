#!/usr/bin/env python3
"""Check real pixels, isolation and resize with QEMU's private VGA test device.

Runs a paused x86 machine, without a disk, guest OS or network adapter. The
built-in qtest socket drives only this VM's VGA registers and framebuffer.
"""
import argparse
from contextlib import ExitStack
from pathlib import Path
import socket
import struct
import subprocess
import tempfile
import time

from smoke_flow import Screen, check, ticket, make_fence, subscribe, encodings


def verify(c, color, ack=True):
    check(c.read(4) == bytes([0, 0, 0, 1]), "one update expected")
    area = struct.unpack(">HHHHi", c.read(12))
    check(area == (0, 0, 32, 1, 0), f"wrong region {area}")
    pixels = c.read(4 * 32)
    rgb = pixels[0::4] + pixels[1::4] + pixels[2::4]
    check(rgb == bytes([color]) * len(rgb), f"stale or torn pixels, expected {color}")
    serial = ticket(c)
    if ack:
        c.sock.sendall(make_fence(serial))
    return serial


def exercise(stack, path, dev):
    s = stack.enter_context(socket.socket(socket.AF_UNIX))
    s.settimeout(5)
    s.connect(dev)
    f = stack.enter_context(s.makefile("rb", buffering=0))

    def batch(commands):
        s.sendall("".join(line + "\n" for line in commands).encode("ascii"))
        for _ in commands:
            reply = f.readline()
            check(reply.startswith(b"OK"), f"qtest failure {reply}")

    def mode(w, h):
        # Bochs VBE indices and the ISA VGA linear framebuffer address come
        # from QEMU include/hw/display/bochs-vbe.h. Disable, configure, enable.
        commands = []
        for reg, value in ((4, 0), (1, w), (2, h), (3, 32), (4, 1)):
            commands.extend((f"outw 0x1ce {reg}", f"outw 0x1cf {value}"))
        commands.extend(("inb 0x3da", "outb 0x3c0 0x20"))
        batch(commands)

    def paint(value, offset=0):
        batch([f"memset {0xe0000000 + offset:#x} 128 {value}"])

    mode(640, 480)
    fast = Screen(path, stack)
    slow = Screen(path, stack)
    for c in fast, slow:
        encodings(c, 0, -223, -312, -313)
        c.sock.sendall(make_fence(ticket(c)))
        check(c.read(1) == bytes([150]), "no invitation")
        subscribe(c, area=(0, 0, 32, 1))
        verify(c, 0)
    # Advance only after reading the new pixels on the healthy connection.
    # Block the other client with exactly two acknowledged-later updates.
    outstanding = []
    for color in (17, 34, 51, 68, 85, 102, 119):
        paint(color)
        verify(fast, color)
        if len(outstanding) < 2:
            outstanding.append(verify(slow, color, False))
    slow.quiet(.1)
    first, second = outstanding
    slow.sock.sendall(make_fence(first))
    latest = verify(slow, 119, False)
    slow.sock.sendall(make_fence(first))
    paint(136)
    verify(fast, 136)
    slow.quiet(.1)
    slow.sock.sendall(make_fence(second))
    verify(slow, 136)
    slow.sock.sendall(make_fence(latest))
    # Touch the next 32 pixels, entirely outside the subscription.
    paint(77, 128)
    for c in slow, fast:
        c.quiet(.15)
    # Switching to a black surface must erase old pixels even though the
    # new zero-initialized server buffer matches the producer exactly.
    mode(800, 600)
    for c in fast, slow:
        check(c.read(4) == bytes([0, 0, 0, 1]), "missing resize")
        info = struct.unpack(">HHHHi", c.read(12))
        check(info == (0, 0, 800, 600, -223), f"wrong resize {info}")
        verify(c, 0)
    paint(153)
    for c in slow, fast:
        verify(c, 153)
        c.quiet(.1)
    print("slow peer: 17,34,119,136; fast peer: all eight updates; black resize and recovery OK")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("qemu", type=Path)
    parser.add_argument("--firmware", type=Path)
    parser.add_argument("--accel", choices=("kvm", "tcg"), default="tcg")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="evq-damage-") as tmp:
        path = str(Path(tmp) / "rfb")
        dev = str(Path(tmp) / "vga")
        cmd = [str(args.qemu.resolve()), "-S", "-nodefaults", "-no-user-config",
               "-machine", f"pc,accel={args.accel}", "-m", "64", "-display", "none",
               "-vga", "none", "-device", "isa-vga", "-nic", "none",
               "-qtest", f"unix:{dev},server=on,wait=off", "-qtest-log", "/dev/null",
               "-vnc", f"unix:{path},evq-refresh=on,evq-flow=on"]
        if args.firmware:
            cmd += ["-L", str(args.firmware)]
        with subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL) as vm:
            try:
                for _ in range(250):
                    if (Path(path).is_socket() and Path(dev).is_socket()) or vm.poll() is not None:
                        break
                    time.sleep(.02)
                with ExitStack() as stack:
                    exercise(stack, path, dev)
                    check(vm.poll() is None, "QEMU exited")
            finally:
                vm.terminate()
                try:
                    vm.wait(timeout=6)
                except subprocess.TimeoutExpired:
                    vm.kill()


if __name__ == "__main__":
    main()
