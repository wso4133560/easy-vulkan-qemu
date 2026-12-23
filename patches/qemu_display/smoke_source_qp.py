#!/usr/bin/env python3
"""Exercise private source quality feedback on a stationary single-viewer lab.
No images written. Uses the same QEMU socket and AVC checks as smoke_first_gl.
"""
import argparse
from contextlib import ExitStack
from pathlib import Path
import struct

from smoke import Screen
from smoke_first_gl import decode, full
from smoke_flow import check, invite, make_fence, subscribe


def change(c, token, qp, tag=b'EVQ5', flags=0x80000000):
    payload = tag + struct.pack('>I', qp) + token
    c.sock.sendall(make_fence(payload, flags))
    check(c.read(25) == make_fence(payload, flags & 3), 'wrong request echo')


def test(path, enabled):
    with ExitStack() as stack:
        c = Screen(path, stack)
        invite(c, 50)
        subscribe(c)
        token, first = full(c)
        original = decode(first, c.w, c.h)
        c.quiet(.12)
        # A directive that does not match a live video ticket is inert.
        stages = [('stale', 36), ('low', 20), ('high', 47), ('other', 25),
                  ('flags', 27), ('verify', 0), ('reduce', 35), ('restore', 0)]
        old = bytes(8)
        sizes = []
        for stage, qp in stages:
            valid = stage in ('verify', 'reduce', 'restore')
            echo_for = old if stage == 'stale' else token
            change(c, echo_for, qp, b'EVQX' if stage == 'other' else b'EVQ5',
                   0x80000003 if stage == 'flags' else 0x80000000)
            if valid:
                change(c, token, 44)  # cannot replace a pending directive
            c.quiet(.08)
            c.sock.sendall(make_fence(token))
            c.request()
            old = token
            token, data = full(c)
            check(old != token, 'an ordinary frame ticket was reused')
            if valid and enabled:
                payload = b'EVQ6' + struct.pack('>I', qp) + old
                check(c.read(25) == make_fence(payload, 0x80000000),
                      'quality change not acknowledged by the encoder')
                c.sock.sendall(make_fence(payload, 0))
            c.quiet(.08)
            frame = decode(data, c.w, c.h)
            sizes.append(len(data))
            if stage == 'restore':
                error = sum(abs(a - b) for a, b in zip(original, frame)) / len(frame)
                check(error < 2, f'full-quality image did not return: {error}')
        if enabled:
            check(sizes[-2] < .8 * sizes[-1], 'payload did not respond to quality')
        else:
            check(sizes[-2] == sizes[-1], 'disabled build changed quality')
        if enabled:
            # A still request is valid only after a previous reduction.
            change(c, token, 0, b'EVQ7')
            c.quiet(.12)
            change(c, token, 36)
            c.sock.sendall(make_fence(token))
            c.request()
            old = token
            token, reduced = full(c)
            status = b'EVQ6' + struct.pack('>I', 36) + old
            check(c.read(25) == make_fence(status, 0x80000000), 'reduction missing')
            c.sock.sendall(make_fence(status, 0))
            change(c, token, 25, b'EVQ7')
            c.quiet(.08)
            change(c, token, 0, b'EVQ7')
            c.sock.sendall(make_fence(token))
            old = token
            token, restored = full(c)
            status = b'EVQ6' + struct.pack('>I', 0) + old
            check(c.read(25) == make_fence(status, 0x80000000), 'still restore missing')
            c.sock.sendall(make_fence(status, 0))
            check(len(reduced) < .8 * len(restored), 'did not restore original quality')
            check(decode(restored, c.w, c.h) == original, 'changed static pixels')
            change(c, token, 0, b'EVQ7')
            c.quiet(.16)
            print('PASS one full-quality still without a new subscription')
            # A final change can have been queued just as the source
            # became stationary. Retire only a live, unsubmitted change.
            change(c, token, 0, b'EVQ8')
            c.quiet(.08)
            change(c, token, 0)
            change(c, token, 0, b'EVQ8')  # the initial zero probe is inert
            c.quiet(.08)
            c.sock.sendall(make_fence(token))
            c.request()
            old = token
            token, _ = full(c)
            status = b'EVQ6' + struct.pack('>I', 0) + old
            check(c.read(25) == make_fence(status, 0x80000000), 'probe was replaced')
            c.sock.sendall(make_fence(status, 0))
            for wanted in (38, 0):
                if not wanted:
                    change(c, token, 37)
                    c.sock.sendall(make_fence(token))
                    c.request()
                    old = token
                    token, _ = full(c)
                    status = b'EVQ6' + struct.pack('>I', 37) + old
                    check(c.read(25) == make_fence(status, 0x80000000), 'warmup missing')
                    c.sock.sendall(make_fence(status, 0))
                change(c, token, wanted)
                change(c, old, 0, b'EVQ8')
                change(c, token, 31, b'EVQ8')
                change(c, token, 0, b'EVQ8', 0x80000003)
                c.quiet(.15)
                change(c, token, 0, b'EVQ8')
                c.sock.sendall(make_fence(token))
                old = token
                token, restored = full(c)
                status = b'EVQ6' + struct.pack('>I', 0) + old
                check(c.read(25) == make_fence(status, 0x80000000), 'idle job was not settled')
                c.sock.sendall(make_fence(status, 0))
                check(decode(restored, c.w, c.h) == original, 'idle job changed output')
                change(c, old, 0, b'EVQ8')
                change(c, token, 0, b'EVQ8')
                c.quiet(.12)
            print('PASS idle control settled once on its original ticket')
        c.sock.sendall(make_fence(token))
        c.quiet(.12)
        print('PASS private quality echo, credit, range, stale and forced IDR', enabled, sizes)

    with ExitStack() as stack:
        c = Screen(path, stack)
        invite(c, 50)
        subscribe(c)
        token, data = full(c)
        check(len(data) == len(first), 'a setting leaked into the next connection')
        change(c, token, 45)
        # Leave with a pending request, before any subsequent GL job.
    with ExitStack() as stack:
        c = Screen(path, stack)
        invite(c, 50)
        subscribe(c)
        token, data = full(c)
        check(len(data) == len(first), 'pending change leaked after disconnect')
        c.sock.sendall(make_fence(token))
        c.quiet(.14)
        print('PASS independent session and pending change cancellation')


if __name__ == '__main__':
    args = argparse.ArgumentParser(description=__doc__)
    args.add_argument('socket', type=Path)
    args.add_argument('--expect', required=True, choices=('on', 'off'))
    a = args.parse_args()
    check(a.socket.is_socket(), 'test socket unavailable')
    test(str(a.socket), a.expect == 'on')
