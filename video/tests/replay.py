"""Opt-in NVDEC integration. Each fixture directory has decode.bin and reference.sha256."""
from concurrent.futures import ThreadPoolExecutor
import csv
import hashlib
from pathlib import Path
import struct
import sys
import tempfile
import time

from transport import Bar, Client, MIB, check, launch, stop


class Capture:
    def __init__(self, directory):
        self.packets = []
        self.reference = (directory / "reference.sha256").read_text().split()
        with (directory / "decode.bin").open("rb") as f:
            while header := f.read(16):
                op, a, b, c = struct.unpack("<4I", header)
                check(op in (1, 2), "unrecognized capture record")
                size = a + 16 * b + c if op == 1 else 0
                check(size <= 7 * MIB, "oversized capture record")
                data = f.read(size)
                check(len(data) == size, "truncated record")
                self.packets.append((op, a, b, c, data))
        check(self.packets[0][0] == 1 and self.reference, "empty capture")
        self.shape = struct.unpack_from("<II", self.packets[0][4])
        self.size = self.shape[0] * self.shape[1] * 3 // 2
        check(self.size < 8 * MIB, "large surface")

    def play(self, client, sync=None, after_first=None):
        check(client.request(1) == (0, self.size), "OPEN failed")
        if sync:
            sync.wait(timeout=10)
        found, frames, decoded = {}, [], 0
        bar, pos, out = client.bar, client.base + MIB, client.base + 8 * MIB
        # The end of a smaller stream is inside a larger one's output region.
        guard = out + self.size
        bar.mem[guard:guard+8] = b"endguard"
        for op, a, b, c, data in self.packets:
            if op == 1:
                bar.mem[pos:pos+len(data)] = data
                check(client.request(2, a, b, c) == (0, self.size),
                      (self.shape, "PICTURE", decoded))
                found[data[16]] = hashlib.sha256(bar.mem[out:guard]).hexdigest()
                check(bar.mem[guard:guard+8] == b"endguard", "slot overflow")
                decoded += 1
                if decoded == 1 and after_first:
                    after_first()
            else:
                check(found[a] == self.reference[len(frames)], (self.shape, "pixel", len(frames)))
                frames.append(found[a])
        check(frames == self.reference, "display order or frame count changed")
        check(client.request(3) == (0, 0), "CLOSE failed")
        client.release()
        return decoded, len(frames)


def invalid(client, capture):
    check(client.request(1) == (0, capture.size), "OPEN before invalid length")
    check(client.request(2, 912, 1, 0xffffffff) == (1, 0), "accepts invalid length")
    check(client.request(3) == (0, 0), "CLOSE after invalid request")
    client.release()


def exercise(root, inputs, output, context="private"):
    import threading
    captures = [Capture(Path(name)) for name in inputs]
    a, b = Bar(root / "a"), Bar(root / "b")
    timing = root / "row.csv"
    proc = launch(root, [a, b], "--initialize", "--context", context,
                  "--output", output, "--timing", timing,
                  "--hint-ms", "800", "--fresh-ms", "350", "--idle-ms", "1100")
    results = []
    try:
        first, last = captures[0], captures[-1]
        # A probe must not own the eventual playback decoder, even on another BAR.
        a.put(24, 1)
        probe = Client(proc, a, 0, 1, first.shape)
        check(probe.request(1) == (0, first.size), "probe")
        results.append(first.play(Client(proc, b, 1, 2, first.shape)))
        probe.release()
        invalid(Client(proc, a, 1, 3, first.shape), first)
        for n, capture in enumerate(captures):
            results.append(capture.play(Client(proc, a, n % 2, n + 4, capture.shape)))
        for n, other in enumerate((first, last)):
            barrier = threading.Barrier(2)
            with ThreadPoolExecutor(2) as pool:
                jobs = [pool.submit(item.play, Client(proc, bar, slot, 101 + 2*n + slot,
                                                      item.shape), barrier)
                        for slot, (bar, item) in enumerate(((a, first), (b, other)))]
                results.extend(job.result() for job in jobs)
        time.sleep(1.5)
        results.append(first.play(Client(proc, a, 1, 201, first.shape)))
    except BaseException:
        print((root / "run.log").read_text()[-1800:], file=sys.stderr)
        raise
    finally:
        stop(proc)
    with timing.open() as f:
        rows = list(csv.DictReader(f))
    for bar_id in ("0", "1"):
        for slot_id in ("0", "1"):
            observed = [int(row["seq"]) for row in rows
                        if row["bar"] == bar_id and row["slot"] == slot_id]
            check(observed == list(range(1, len(observed) + 1)), "unexpected sequence")
    decoded, displayed = map(sum, zip(*results))
    check(sum(row["op"] == "2" and row["status"] == "0" for row in rows) == decoded,
          "missing pictures in timing log")
    check(sum(row["status"] != "0" for row in rows) == 1, "unaccounted error")
    check(all(int(r["publish_hi_ns"]) >= int(r["publish_lo_ns"]) >=
              int(r["pickup_ns"]) > 0 for r in rows), "invalid timing")
    print("PASS", output, context, [c.shape for c in captures], len(results), "sessions,",
          decoded, "decoded,", displayed, "display hashes, dual streams and restart")


if __name__ == "__main__":
    if len(sys.argv) < 3:
        raise SystemExit("usage: replay.py HOST FIXTURE_DIR [FIXTURE_DIR ...]")
    for context in ("private", "shared"):
        for mode in ("direct", "staged"):
            with tempfile.TemporaryDirectory() as tmp:
                exercise(Path(tmp), sys.argv[2:], mode, context)
