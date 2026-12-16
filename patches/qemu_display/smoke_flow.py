#!/usr/bin/env python3
"""Check negotiated RFB flow control on a private, diskless, paused QEMU."""
import argparse
from contextlib import ExitStack
from pathlib import Path
import struct
import subprocess
import tempfile
import time

from smoke import Screen


def check(ok, message):
    if not ok:
        raise ValueError(message)


def encodings(c, *ids):
    c.sock.sendall(struct.pack(">BBH" + "i" * len(ids), 2, 0, len(ids), *ids))


def make_fence(payload, flags=1):
    return struct.pack(">BxxxIB", 248, flags, len(payload)) + payload


def ticket(c):
    header = c.read(9)
    check(header == make_fence(bytes(8), 0x80000001)[:9],
          f"unexpected fence {header.hex()}")
    ident = c.read(8)
    check(any(ident), "empty id")
    return ident


def subscribe(c, on=True, area=None):
    c.sock.sendall(struct.pack(">BBHHHH", 150, on, *(area or (0, 0, c.w, c.h))))


def invite(c, codec=0):
    encodings(c, codec, -312, -313)
    probe = ticket(c)
    c.sock.sendall(make_fence(bytes(8)))
    c.quiet(.05)
    c.sock.sendall(make_fence(probe))
    check(c.read(1) == bytes([150]), "no subscription invitation")


def partial(c, area):
    check(c.read(4) == bytes([0, 0, 0, 1]), "one partial update expected")
    header = struct.unpack(">HHHHi", c.read(12))
    check(header == (*area, 0), f"wrong area {header}, expected {area}")
    c.read(4 * area[2] * area[3])
    return ticket(c)


def run(path, stack, enabled, avc):
    fast = Screen(path, stack)
    slow = Screen(path, stack)
    encodings(fast, 0, -312)
    fast.quiet(.1)
    encodings(fast, 0, -313)
    fast.quiet(.1)
    fast.request()
    ref = fast.frame()
    slow.request()
    check(slow.frame() == ref, "initial frame mismatch")
    if not enabled:
        encodings(fast, 0, -312, -313)
        fast.quiet(.15)
        fast.request()
        check(fast.frame() == ref, "default pull failed")
        return

    # No response to the probe: keep servicing requests as usual.
    encodings(fast, 0, -312, -313)
    ticket(fast)
    fast.request()
    check(fast.frame() == ref, "unconfirmed probe changed pull mode")
    invite(slow)
    subscribe(slow)
    slow.quiet(.08)
    for size in [0, 9, 64]:
        data = bytes(range(size))
        slow.sock.sendall(make_fence(data, 0x80000007))
        check(slow.read(9 + size) == make_fence(data, 3), "bad fence echo")
    sent = []
    for _ in range(2):
        slow.request()
        check(slow.frame() == ref, "forced update failed")
        sent.append(ticket(slow))
    check(sent[0] != sent[1], "ticket reused")
    slow.request()
    slow.quiet(.15)
    fast.request()
    check(fast.frame() == ref, "other connection blocked")
    slow.sock.sendall(make_fence(sent[1]) * 2)
    check(slow.frame() == ref, "pending force lost")
    third = ticket(slow)
    slow.request()
    slow.quiet(.14)
    slow.sock.sendall(make_fence(sent[0]))
    check(slow.frame() == ref, "out of order response lost")
    fourth = ticket(slow)
    slow.request(True)
    subscribe(slow, False)
    check(slow.read(1) == bytes([150]), "missing stop")
    subscribe(slow, False)
    check(slow.read(1) == bytes([150]), "missing repeated stop")
    slow.quiet(.12)
    slow.request()
    check(slow.frame() == ref, "pull mode not restored")
    slow.quiet(.08)
    # First subscription may start without a separate framebuffer request.
    sub = Screen(path, stack)
    invite(sub)
    subscribe(sub, area=(13, 7, 39, 17))
    one = partial(sub, (13, 7, 39, 17))
    subscribe(sub, area=(sub.w - 3, sub.h - 5, 65535, 65535))
    two = partial(sub, (sub.w - 3, sub.h - 5, 3, 5))
    subscribe(sub, area=(0, 0, 41, 21))
    sub.quiet(.1)
    sub.sock.sendall(make_fence(one))
    three = partial(sub, (0, 0, 41, 21))
    sub.sock.sendall(make_fence(two) + make_fence(three))
    subscribe(sub, area=(sub.w, sub.h, 100, 100))
    sub.quiet(.15)
    sub.request()
    check(sub.frame() == ref, "force outside subscription failed")
    sub.sock.sendall(make_fence(ticket(sub)))
    encodings(sub, 0)
    check(sub.read(1) == bytes([150]), "feature withdrawal failed")
    sub.request()
    check(sub.frame() == ref, "feature withdrawal lost frame")
    subscribe(slow)
    for _ in range(2):
        slow.request()
        slow.frame()
        ticket(slow)
    slow.request()
    slow.sock.sendall(make_fence(third) + make_fence(fourth))
    slow.quiet(.12)
    subscribe(slow, False)
    check(slow.read(1) == bytes([150]), "missing stop with pending force")
    check(slow.frame() == ref, "stop lost explicit force")
    bad = Screen(path, stack)
    invite(bad)
    bad.sock.sendall(make_fence(bytes(65), 0x80000000)[:9])
    try:
        check(not bad.sock.recv(1), "invalid length accepted")
    except ConnectionResetError:
        pass
    fast.request()
    check(fast.frame() == ref, "bad peer affected healthy connection")
    if avc:
        from h264.smoke_h264 import keyframe
        client = Screen(path, stack)
        invite(client, 50)
        subscribe(client)
        for _ in range(3):
            check(keyframe(client) > 0, "empty key frame")
            client.sock.sendall(make_fence(ticket(client)))
            if _ != 2:
                client.request()
        client.quiet(.1)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("qemu", type=Path)
    parser.add_argument("--firmware", type=Path)
    parser.add_argument("--accel", default="tcg", choices=["kvm", "tcg"])
    parser.add_argument("--h264", action="store_true")
    args = parser.parse_args()
    for enabled in (False, True):
        with tempfile.TemporaryDirectory(prefix="evq-flow-") as tmp:
            path = str(Path(tmp) / "vnc")
            opt = ",evq-flow=on" if enabled else ""
            if args.h264:
                opt += ",evq-h264=on"
            cmd = [str(args.qemu.resolve()), "-S", "-nodefaults", "-no-user-config",
                   "-machine", f"pc,accel={args.accel}", "-m", "64", "-display", "none",
                   "-vga", "std", "-nic", "none", "-vnc", f"unix:{path},evq-refresh=on{opt}"]
            if args.firmware:
                cmd += ["-L", str(args.firmware)]
            with subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL) as vm:
                try:
                    for _ in range(250):
                        if Path(path).is_socket() or vm.poll() is not None:
                            break
                        time.sleep(.02)
                    with ExitStack() as clients:
                        run(path, clients, enabled, args.h264)
                        check(vm.poll() is None, "QEMU exited")
                finally:
                    vm.terminate()
                    try:
                        vm.wait(timeout=6)
                    except subprocess.TimeoutExpired:
                        vm.kill()
                print(f"flow={enabled} h264={args.h264} ok")


if __name__ == "__main__":
    main()
