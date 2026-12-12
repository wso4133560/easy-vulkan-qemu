"""No GPU required. Exercise an actual worker against two private, disposable BARs."""
import ctypes
import mmap
import os
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

MIB = 1 << 20
SIZE = 32 * MIB
WORKER = Path(sys.argv[1]).resolve()

# Match the UMD's release/acquire operations. struct.pack_into may temporarily
# zero the destination before writing a control word, exposing a second request.
_atomic = ctypes.CDLL("libatomic.so.1")
_load = getattr(_atomic, "__atomic_load_4")
_load.argtypes = (ctypes.c_void_p, ctypes.c_int)
_load.restype = ctypes.c_uint32
_store = getattr(_atomic, "__atomic_store_4")
_store.argtypes = (ctypes.c_void_p, ctypes.c_uint32, ctypes.c_int)
_store.restype = None
ACQUIRE, RELEASE = 2, 3


def check(condition, detail):
    if not condition:
        raise AssertionError(detail)


def wait(process, predicate, timeout=10):
    until = time.monotonic() + timeout
    while not predicate():
        check(process.poll() is None, f"worker exited with {process.returncode}")
        check(time.monotonic() < until, "worker timeout")
        time.sleep(0.0005)


class Bar:
    def __init__(self, path):
        self.path = path
        with path.open("w+b") as f:
            f.truncate(SIZE)
            self.mem = mmap.mmap(f.fileno(), SIZE)

    def get(self, offset):
        word = ctypes.c_uint32.from_buffer(self.mem, offset)
        return _load(ctypes.byref(word), ACQUIRE)

    def put(self, offset, *values):
        if len(values) == 1:
            word = ctypes.c_uint32.from_buffer(self.mem, offset)
            _store(ctypes.byref(word), values[0], RELEASE)
        else:
            struct.pack_into(f"<{len(values)}I", self.mem, offset, *values)


class Client:
    def __init__(self, process, bar, slot, session, shape):
        self.proc, self.bar = process, bar
        self.base = slot * (16 * MIB)
        self.ctl = self.base + 4096
        self.shape = shape
        wait(process, lambda: bar.get(self.ctl) == 0)
        bar.put(self.ctl, os.getpid())
        bar.put(self.ctl + 12, session)

    def request(self, op, picture=0, tiles=0, bits=0):
        c, bar = self.ctl, self.bar
        seq = (bar.get(c + 4) + 1) & 0xffffffff
        bar.put(c + 16, op, *self.shape, picture, tiles, bits)
        bar.put(c + 4, seq)
        wait(self.proc, lambda: bar.get(c + 8) == seq, 15)
        return bar.get(c + 40), bar.get(c + 44)

    def release(self):
        self.bar.put(self.ctl, 0xffffffff)
        wait(self.proc, lambda: self.bar.get(self.ctl) == 0)


def launch(root, bars, *options, name="run"):
    args = [WORKER]
    for item in bars:
        args.extend(["--bar", item.path])
    path = root / (name + ".log")
    with path.open("wb") as log:
        process = subprocess.Popen([*args, *options], stderr=log)
    try:
        wait(process, lambda: path.read_text().count("READY pid=") == len(bars), 20)
    except BaseException:
        process.terminate()
        process.wait(timeout=10)
        print(path.read_text(), file=sys.stderr)
        raise
    return process


def stop(process):
    process.terminate()
    check(process.wait(timeout=15) == 0, "unclean stop")


def tests(root):
    a, b = [Bar(root / name) for name in ("first", "second")]
    args = [WORKER, "--bar", a.path, "--bar", b.path]

    def reject(*options):
        before = [bar.mem[:8192] for bar in (a, b)]
        p = subprocess.run(args + list(options), capture_output=True, timeout=5)
        check(p.returncode == 2, (options, p.returncode, p.stderr))
        check(before == [bar.mem[:8192] for bar in (a, b)], "refused task mutated BAR")

    for opts in ((), ("--initialize", "--adopt-idle"), ("--adopt-idle",),
                 ("--initialize", "--profile", "641x360"),
                 ("--initialize", "--profile", "garbage"),
                 ("--initialize", "--profile", "1280x720extra"),
                 ("--initialize", "--profile", "4096x4096"),
                 ("--initialize", "--output", "unexpected"),
                 ("--initialize", "--context", "unexpected"),
                 ("--initialize", "--device", "-1"),
                 ("--initialize", "--pin-mib", "65"),
                 ("--initialize", "--pin-mib", "1", "--output", "staged"),
                 ("--initialize", "--device", "2147483648"),
                 ("--initialize", "--hint-ms", "70000"),
                 ("--initialize", "--hint-ms", "-1"),
                 ("--initialize", "--bar", b.path)):
        reject(*opts)
    b.mem[:4] = b"busy"
    reject("--initialize")
    b.mem[:4] = bytes(4)
    csv = root / "timing.csv"
    proc = launch(root, [a, b], "--initialize", "--profile", "auto",
                  "--context", "shared", "--device", "0", "--pin-mib", "4",
                  "--output", "direct", "--timing", csv)
    try:
        reject("--adopt-idle")
        for bar in (a, b):
            check(bar.mem[:8] == b"EDGEIV42" and bar.get(8) == 42 and
                  bar.get(12) == SIZE and bar.get(20) > 0, "invalid IV42 header")
            for slot in (0, 1):
                client = Client(proc, bar, slot, 50 + slot, (641, 360))
                check(client.request(1) == (1, 0), "invalid extent accepted")
                check(client.request(2, 912, 1, 1) == (1, 0), "picture without stream")
                client.release()
        # A stale or torn sequence cannot submit a second picture.
        client = Client(proc, a, 0, 64, (641, 360))
        seq = a.get(client.ctl + 8)
        check(seq > 0, "sequence setup")
        a.put(client.ctl + 4, 0)
        time.sleep(0.05)
        check(a.get(client.ctl + 8) == seq, "nonconsecutive request executed")
        a.put(client.ctl + 4, seq)
        check(client.request(1) == (1, 0), "could not resume the sequence")
        client.release()

        # Zero is a real request after 0xffffffff, including across handover.
        b.put(4100, 0xffffffff)
        b.put(4104, 0xffffffff)
        b.put(4136, 0)
        wrap = Client(proc, b, 0, 65, (641, 360))
        check(wrap.request(1) == (1, 0) and b.get(4104) == 0, "uint32 wrap failed")
        wrap.release()
        a.put(16, 77)
        snapshot = [item.mem[:8192] for item in (a, b)]
    finally:
        stop(proc)
    reject("--initialize")
    reject("--adopt-idle", "--timing", csv)
    b.put(4096, 24)
    reject("--adopt-idle")
    b.put(4096, 0)
    b.put(4100, b.get(4104) + 1)
    reject("--adopt-idle")
    b.put(4100, b.get(4104))
    adopt = launch(root, [a, b], "--adopt-idle", "--context", "private", "--profile", "strict",
                   "--output", "staged", name="resume")
    try:
        check(snapshot == [item.mem[:8192] for item in (a, b)], "handover reset state")
    finally:
        stop(adopt)
    check(len(csv.read_text().splitlines()) == 11, "lost timing records")
    print("PASS exclusive two-BAR initialization, invalid commands and idle handover")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as folder:
        tests(Path(folder))
