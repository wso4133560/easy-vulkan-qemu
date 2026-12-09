#!/usr/bin/env python3
"""Sample a marker on a local QEMU RFB console and optionally send F8."""
import argparse
import math
import socket
import struct
import time


def read_exact(stream, size):
    data = stream.read(size)
    if len(data) != size:
        raise EOFError("RFB server closed the connection")
    return data


def negotiate(sock, stream):
    if read_exact(stream, 12) != b"RFB 003.008\n":
        raise ValueError("Expected RFB 3.8")
    sock.sendall(b"RFB 003.008\n")
    count = read_exact(stream, 1)[0]
    if 1 not in read_exact(stream, count):
        raise ValueError("Local console does not offer security type None")
    sock.sendall(b"\x01")
    if read_exact(stream, 4) != bytes(4):
        raise ValueError("RFB handshake failed")
    sock.sendall(b"\x01")  # Shared client
    init = read_exact(stream, 24)
    width, height = struct.unpack_from(">HH", init)
    length, = struct.unpack_from(">I", init, 20)
    if length > 1 << 20:
        raise ValueError("Invalid RFB desktop name length")
    read_exact(stream, length)
    fmt = struct.pack(">BBBBHHHBBB3x", 32, 24, 0, 1, 255, 255, 255, 16, 8, 0)
    sock.sendall(bytes(4) + fmt + struct.pack(">BBHii", 2, 0, 2, 0, -223))
    return width, height


def pixel_update(stream, geometry, x, y):
    while True:
        msg = read_exact(stream, 1)[0]
        if msg == 0:
            break
        if msg == 2:  # Bell
            continue
        if msg == 3:  # ServerCutText
            length, = struct.unpack(">3xI", read_exact(stream, 7))
            if length > 1 << 20:
                raise ValueError("Unexpected RFB text length")
            read_exact(stream, length)
            continue
        raise ValueError(f"Unsupported server message {msg}")
    count, = struct.unpack(">xH", read_exact(stream, 3))
    pixel = None
    nbytes = 0
    for _ in range(count):
        left, top, rw, rh, enc = struct.unpack(">HHHHi", read_exact(stream, 12))
        if enc == -223:  # DesktopSize after a guest display-mode change
            if rw <= x or rh <= y:
                raise ValueError(f"Sample point outside resized desktop {rw}x{rh}")
            geometry[:] = [rw, rh]
            print(f"RESIZE {rw} {rh}", flush=True)
            continue
        if enc != 0 or left + rw > geometry[0] or top + rh > geometry[1]:
            raise ValueError(f"Unexpected RFB update {left, top, rw, rh, enc}")
        data = read_exact(stream, rw * rh * 4)
        nbytes += len(data)
        if left <= x < left + rw and top <= y < top + rh:
            index = 4 * ((y - top) * rw + x - left)
            blue, green, red = data[index:index + 3]
            pixel = red, green, blue
    return pixel, nbytes


def marker(rgb):
    red, green, blue = rgb
    hi = (red - 32 + 6) // 12
    lo = (green - 32 + 6) // 12
    ident = 16 * hi + lo
    state = int(blue >= 128)
    if not (0 <= hi <= 15 and 0 <= lo <= 15 and 1 <= ident <= 240):
        return None
    expected = (32 + 12 * hi, 32 + 12 * lo, 32 + 8 * (ident % 7) + 128 * state)
    if max(abs(a - b) for a, b in zip(rgb, expected)) <= 2:
        return ident, state
    return None


def observe(sock, args):
    sock.settimeout(min(args.seconds, 15))
    with sock.makefile("rb") as stream:
        width, height = negotiate(sock, stream)
        geometry = [width, height]
        x, y = args.point
        if not (0 <= x < width and 0 <= y < height):
            raise ValueError(f"Point outside {width}x{height}")
        print(f"OBSERVER host-rfb point={x},{y} geometry={width}x{height}", flush=True)
        deadline = time.monotonic() + args.seconds
        request = struct.pack(">BBHHHH", 3, 0, x, y, 1, 1)
        seen = sent = reads = nbytes = 0
        pending = previous = candidate = None
        intervals = []
        while time.monotonic() < deadline:
            start = time.monotonic()
            sock.sendall(request)
            rgb, byte_count = pixel_update(stream, geometry, x, y)
            now = time.monotonic() * 1000
            reads += 1
            nbytes += byte_count
            if seen:
                if previous is not None:
                    intervals.append(now - previous)
                previous = now
            value = marker(rgb) if rgb else None
            if not seen:
                # The Windows desktop is already visible before the probe starts.
                # Confirm two progressing low sequence numbers before recording.
                if value and candidate and candidate[0] < value[0] <= candidate[0] + 20:
                    seen, prior_state, prior_time = candidate
                    print(f"VISIBLE {seen} {prior_state} {prior_time:.3f}", flush=True)
                    previous = prior_time
                elif value and value[0] <= 24:
                    if candidate is None or candidate[0] != value[0]:
                        candidate = (*value, now)
                elif value is None:
                    candidate = None
            if seen and value and value[0] != seen:
                seen, state = value
                print(f"VISIBLE {seen} {state} {now:.3f}", flush=True)
                if state == pending:
                    pending = None
                if args.input and pending is None and sent < 12 and 12 + 17 * sent <= seen < 235:
                    event_time = time.monotonic() * 1000
                    f8 = 0xffc5
                    sock.sendall(struct.pack(">BB2xI", 4, 1, f8) + struct.pack(">BB2xI", 4, 0, f8))
                    sent += 1
                    pending = 1 - state
                    print(f"INPUT {sent} {pending} {event_time:.3f}", flush=True)
                if seen == 240:
                    break
            delay = args.interval_ms / 1000 - (time.monotonic() - start)
            if delay > 0:
                time.sleep(delay)
        intervals.sort()
        p95 = intervals[math.ceil(0.95 * len(intervals)) - 1] if intervals else 0
        print(f"SAMPLING {len(intervals)} {p95:.3f} {max(intervals, default=0):.3f}")
        print(f"RFB updates={reads} raw_pixel_bytes={nbytes} last_id={seen}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    endpoints = parser.add_mutually_exclusive_group(required=True)
    endpoints.add_argument("--port", type=int, help="localhost TCP port")
    endpoints.add_argument("--unix", help="local RFB UNIX socket")
    parser.add_argument("--point", type=int, nargs=2, default=(32, 32))
    parser.add_argument("--seconds", type=float, default=180)
    parser.add_argument("--interval-ms", type=float, default=12)
    parser.add_argument("--input", action="store_true", help="send paired F8 events to the probe")
    args = parser.parse_args()
    if args.seconds <= 0 or args.interval_ms <= 0:
        parser.error("Sampling duration and interval must be positive")
    if args.unix:
        with socket.socket(socket.AF_UNIX) as sock:
            sock.connect(args.unix)
            observe(sock, args)
    else:
        with socket.create_connection(("127.0.0.1", args.port), timeout=10) as sock:
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            observe(sock, args)


if __name__ == "__main__":
    main()
