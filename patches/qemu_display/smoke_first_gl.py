#!/usr/bin/env python3
"""Check one stationary, full-screen AVC console on a dedicated lab socket.

Requires a fixed test image, a single local client, a log from the running
private build, and FFmpeg. Never sends keyboard or pointer events and never
writes decoded pixels to disk. Do not run against a user's desktop.
"""
import argparse
from contextlib import ExitStack
from pathlib import Path
import re
import struct
import subprocess
import time

from smoke import Screen
from smoke_flow import check, encodings, invite, make_fence, partial, subscribe, ticket


def full(c, ticketed=True):
    check(c.read(4) == bytes([0, 0, 0, 1]), "expected one full update")
    x, y, w, h, codec, size, flags = struct.unpack(">HHHHiII", c.read(20))
    check((x, y, w, h, codec) == (0, 0, c.w, c.h, 50), "wrong geometry or encoding")
    check(0 < w * h <= 4096 * 4096 and 4 < size <= 16 << 20, "invalid picture size")
    data = c.read(size)
    types = {v[0] & 31 for v in data.split(b"\0\0\1") if v}
    check(flags and {5, 7, 8} <= types, "expected independent AVC picture with reset")
    return (ticket(c) if ticketed else None), data


def decode(image, width, height):
    args = ["ffmpeg", "-nostdin", "-v", "error", "-xerror", "-threads", "2",
            "-f", "h264", "-i", "-", "-frames:v", "1", "-pix_fmt", "yuv420p",
            "-f", "rawvideo", "-"]
    frame = subprocess.run(args, input=image, stdout=subprocess.PIPE,
                           timeout=10, check=True).stdout
    check(len(frame) == width * height * 3 // 2, "incomplete AVC decode")
    return frame


def test(path):
    with ExitStack() as clients:
        c = Screen(path, clients)
        width, height = c.w, c.h
        invite(c, 50)
        subscribe(c)
        first, ref = full(c)
        c.quiet(.12)
        c.request()
        second, again = full(c)
        check(first != second, "ticket reuse")
        c.request()
        c.quiet(.24)
        c.sock.sendall(make_fence(first))
        third, resumed = full(c)
        check(third not in (first, second), "duplicate ticket")
        for ident in (second, third):
            c.sock.sendall(make_fence(ident))
        c.quiet(.15)

    # Leave while the first image may still be in flight.
    time.sleep(.5)
    with ExitStack() as clients:
        c = Screen(path, clients)
        invite(c, 50)
        subscribe(c)
        time.sleep(.04)
    time.sleep(.6)

    with ExitStack() as clients:
        c = Screen(path, clients)
        invite(c, 50)
        area = (8, 4, 64, 32)
        subscribe(c, area=area)
        c.sock.sendall(make_fence(partial(c, area)))
    time.sleep(.5)
    with ExitStack() as clients:
        c = Screen(path, clients)
        invite(c, 50)
        subscribe(c)
        check((c.w, c.h) == (width, height), "unexpected desktop resize")
        fourth, rejoined = full(c)
        c.sock.sendall(make_fence(fourth))
        c.quiet(.15)

    base = decode(ref, width, height)
    for image in (again, resumed, rejoined):
        decoded = decode(image, width, height)
        # Independent lossy encodes can differ slightly on the same still.
        changed = sum(abs(x - y) > 16 for x, y in zip(base, decoded))
        check(changed < .005 * len(base), "unexpected change in static test pattern")


def initial_request(path, log, after_invite):
    # Browser order: SetEncodings, mandatory first pull, round trip for
    # Fence, then a second round trip for EnableContinuousUpdates.
    time.sleep(.45)
    log.seek(0, 2)
    with ExitStack() as clients:
        c = Screen(path, clients)
        encodings(c, 50, -312, -313)
        c.request()
        probe = ticket(c)
        time.sleep(.038)
        c.request(True)
        c.sock.sendall(make_fence(probe))
        check(c.read(1) == bytes([150]), "invitation after initial pull")
        time.sleep(after_invite)
        subscribe(c)
        first, img = full(c)
        c.sock.sendall(make_fence(first))
        decode(img, c.w, c.h)
        c.quiet(.16)
    time.sleep(.6)
    trace = log.read(1 << 20).decode("utf-8", "replace")
    check("EVQ-First resident=" in trace, "initial pull started another encoder")
    check("EVQ-NVENC H264 frames=" not in trace, "unexpected bitmap session")

    if after_invite > .1:
        print("PASS delayed first subscription with a large cursor")
        return

    # A pull-only peer can advertise both extensions and never reply
    # to the probe. The pending non-incremental request must still run.
    for confirm in (False, True):
        with ExitStack() as clients:
            c = Screen(path, clients)
            encodings(c, 50, -312, -313)
            start = time.monotonic()
            c.request()
            probe = ticket(c)
            if confirm:
                c.sock.sendall(make_fence(probe))
                check(c.read(1) == bytes([150]), "missing subscription offer")
            _, img = full(c, ticketed=False)
            elapsed = time.monotonic() - start
            check(elapsed < 3, "first pull stalled")
            decode(img, c.w, c.h)
            c.quiet(.12)
            c.request()
            _, img = full(c, ticketed=False)
            decode(img, c.w, c.h)
            c.quiet(.12)
        print("PASS initial pull without subscription", confirm, round(elapsed * 1000), "ms")
    print("PASS early pull followed by continuous subscription")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("socket", type=Path)
    p.add_argument("log", type=Path)
    p.add_argument("--expect", choices=("on", "off"), required=True)
    args = p.parse_args()
    check(args.socket.is_socket() and args.log.is_file(), "missing lab socket or log")
    with args.log.open("rb") as log:
        log.seek(0, 2)
        test(str(args.socket))
        time.sleep(.5)
        text = log.read(1 << 20).decode("utf-8", "replace")
        if args.expect == "on":
            initial_request(str(args.socket), log, .038)
            initial_request(str(args.socket), log, .143)
    found = re.findall(r"EVQ-First resident=([01])", text)
    check(bool(found) == (args.expect == "on"), "unexpected initial encoder path")
    check("EVQ-Flow" in text and "peak=2" in text, "missing two-credit flow event")
    check(not re.search(r"EVQ-GL failed|(?:failures|errors)=[1-9]", text),
          "display error in lab log")
    print("PASS static subscription, force, credit limit, cancellation, crop, rejoin",
          "first-gl", found)


if __name__ == "__main__":
    main()
