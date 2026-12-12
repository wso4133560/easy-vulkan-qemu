"""Opt-in hardware check. No VM access. Runs the two modes on the same capture."""
import csv
import io
from pathlib import Path
import statistics
import subprocess
import sys

from replay import Capture, check


def run(binary, spirv, folder, output=None):
    clip = Capture(folder)
    packet_count = sum(row[0] == 1 for row in clip.packets)
    for mode in ("verify", "render"):
        p = subprocess.run([binary, mode, spirv, folder / "decode.bin"],
                           stdout=subprocess.PIPE, text=True, check=True, timeout=150)
        data = list(csv.DictReader(io.StringIO(p.stdout)))
        if output:
            directory = Path(output)
            directory.mkdir(parents=True, exist_ok=True)
            with (directory / (folder.resolve().name + "-" + mode + ".csv")).open("x") as stream:
                stream.write(p.stdout)
        check(len(data) == packet_count, (mode, len(data), packet_count))
        pictures = iter(data)
        slots, shown = {}, 0
        for op, index, b, c, payload in clip.packets:
            if op == 2:
                if mode == "verify":
                    check(slots[index] == clip.reference[shown], (folder, shown, index))
                shown += 1
                continue
            row = next(pictures)
            check(row["mode"] == mode and int(row["texture"]) == payload[16], "misordered")
            check((int(row["width"]), int(row["height"])) == clip.shape, "shape")
            if mode == "verify":
                check(int(row["readback"]) == clip.size + 4 * clip.shape[0] * clip.shape[1],
                      "missing verification payload")
                check(row["bgra_match"] == "1" and len(row["sha256"]) == 64,
                      "Vulkan conversion differs from CPU")
                slots[payload[16]] = row["sha256"]
            else:
                check(row["readback"] == "0" and not row["sha256"] and not row["bgra_match"],
                      "unexpected host readback in render mode")
        check(shown == len(clip.reference), "not all frames shown")
        us = [float(r["total_us"]) for r in data[1:]]
        print("PASS", mode, clip.shape, "submitted", len(data), "shown", shown,
              "median_us", round(statistics.median(us), 2),
              "p95_us", round(statistics.quantiles(us, n=100, method="inclusive")[94], 2))


if __name__ == "__main__":
    if len(sys.argv) < 4:
        raise SystemExit("usage: vulkan_replay.py TOOL SHADER.spv FIXTURE_DIR [FIXTURE_DIR ...]")
    import os
    for name in sys.argv[3:]:
        run(Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve(), Path(name),
            os.environ.get("EVQ_VK_RECORDS"))
