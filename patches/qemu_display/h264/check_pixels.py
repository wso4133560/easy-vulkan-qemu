#!/usr/bin/env python3
"""Build the standalone encoder and decode known NVENC frame sequences with FFmpeg."""
import argparse
import base64
import csv
import io
import json
import re
from pathlib import Path
import statistics
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
SIZES = [(1024, 768), (1280, 720), (1024, 768)]


def check_reordering(data):
    # A final flush can hide withheld frames. The receiver must be able to
    # render a single submitted picture while waiting for the next request.
    cmd = ["ffmpeg", "-v", "info", "-f", "h264", "-i", "-", "-c:v", "copy",
           "-bsf:v", "trace_headers", "-f", "null", "-"]
    trace = subprocess.run(cmd, input=data, stdout=subprocess.DEVNULL,
                           stderr=subprocess.PIPE, check=True).stderr.decode("utf-8", "replace")
    for name, expected in (("bitstream_restriction_flag", "1"), ("max_num_reorder_frames", "0")):
        values = re.findall(r"\b" + name + r"\s+[01]+\s+=\s+(\d+)", trace)
        if not values or set(values) != {expected}:
            raise ValueError(f"expected {name}={expected} in all SPS, found {values}")


def decoded_pixels(data, w, h, start):
    raw = subprocess.check_output([
        "ffmpeg", "-v", "error", "-xerror", "-threads", "1", "-f", "h264", "-i", "-",
        "-vsync", "0", "-filter_threads", "1", "-pix_fmt", "rgb24", "-f", "rawvideo", "-"
    ], input=data)
    if len(raw) != (16 - start) * w * h * 3:
        raise ValueError("unexpected number of decoded pixels")
    errors = []
    for i in range(start, 16):
        def rgb(x, y):
            off = ((i - start) * w * h + y * w + x) * 3
            return raw[off:off + 3]

        for bar in range(8):
            expected = [235 if bar & mask else 20 for mask in (4, 2, 1)]
            center = rgb(w // 16 + bar * (w // 8), h // 5)
            errors.extend(abs(a - b) for a, b in zip(center, expected))
        markers = [k for k in range(16)
                   if all(abs(c - 127) < 10 for c in rgb(24 + 48 * k, h // 2))]
        if markers != [i]:
            raise ValueError(f"frame {i} marker positions {markers}")
    if max(errors) > 10:
        raise ValueError(f"colour conversion error {max(errors)}")
    return dict(frames=16 - start, marker_matches=16 - start, max_abs=max(errors),
                mean_abs=round(statistics.mean(errors), 3))


def browser_section(w, h, data, packets):
    # The noVNC decoder derives the avc1 identifier from the first SPS.
    sps = next(p for p in re.split(rb"\x00\x00\x00?\x01", data) if p and (p[0] & 31) == 7)
    chunks = []
    offset = 0
    for _, i, size, flags in packets:
        if flags != (2 if i in (0, 8) else 0):
            raise ValueError("unexpected reset")
        chunks.append(base64.b64encode(data[offset:offset+size]).decode("ascii"))
        offset += size
    if offset != len(data) or len(chunks) != 16 or len(sps) < 4:
        raise ValueError("malformed synthetic stream")
    return dict(width=w, height=h, codec="avc1." + sps[1:4].hex(), chunks=chunks)


def write_page(output, sections):
    template = (HERE / "check_webcodecs.html").read_text(encoding="utf-8")
    with output.open("x", encoding="utf-8") as file:
        file.write(template.replace("__EVQ_TEST_STREAM__", json.dumps(sections)))


def run(headers, compiler, page=None):
    sections = []
    results = []
    with tempfile.TemporaryDirectory(prefix="evq-nvenc-") as tmp:
        work = Path(tmp)
        exe = work / "check_pixels"
        subprocess.run([compiler, "-std=c11", "-O2", "-I", str(headers.resolve()),
                        str(HERE / "evq_nvenc.c"), str(HERE / "check_pixels.c"),
                        "-ldl", "-o", str(exe)], check=True, cwd=work)
        output = subprocess.check_output([str(exe)], cwd=work, text=True)
        records = [tuple(map(int, row)) for row in csv.reader(io.StringIO(output))]
        if [(n, i) for n, i, _, _ in records] != [(n, i) for n in range(3) for i in range(16)]:
            raise ValueError("incorrect encoder sequence")
        for n, (w, h) in enumerate(SIZES):
            packets = [r for r in records if r[0] == n]
            data = (work / f"pattern{n}.h264").read_bytes()
            if sum(r[2] for r in packets) != len(data):
                raise ValueError("truncated bitstream")
            offset = sum(r[2] for r in packets[:8])
            if page is not None:
                sections.append(browser_section(w, h, data, packets))
            check_reordering(data[:offset])
            check_reordering(data[offset:])
            results.append(dict(width=w, height=h, full=decoded_pixels(data, w, h, 0),
                                refresh=decoded_pixels(data[offset:], w, h, 8)))
    if page is not None:
        write_page(page, sections)
    return results


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("headers", type=Path, help="include directory containing ffnvcodec")
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--browser-page", type=Path,
                        help="write an offline per-picture browser check to a new HTML file")
    options = parser.parse_args()
    print(json.dumps(run(options.headers, options.cc, options.browser_page), indent=2))
