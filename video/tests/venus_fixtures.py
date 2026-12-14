"""Optional hardware regression for the AV1 bridge, using the IV42 fixtures."""
import argparse
import hashlib
import os
from pathlib import Path
import struct
import subprocess
import tempfile


def run(exe, mode, fixture, loops, output):
    expected = (fixture / "reference.sha256").read_text(encoding="ascii").split()
    capture = fixture / "decode.bin"
    with capture.open("rb") as data:
        op, size, _, _, width, height = struct.unpack("<6I", data.read(24))
    if op != 1 or size != 912 or not expected or not (128 <= width <= 1920 and 128 <= height <= 1088):
        raise ValueError(f"Bad fixture {capture}")
    frame_size = width * height * 3 // 2
    subprocess.run([str(exe), mode, str(capture), str(output), str(loops)], check=True,
                   timeout=60 * loops)
    with output.open("rb") as data:
        for i, digest in enumerate(expected * loops):
            frame = data.read(frame_size)
            if len(frame) != frame_size or hashlib.sha256(frame).hexdigest() != digest.lower():
                raise ValueError(f"{mode} {width}x{height} frame {i} differs")
        if data.read(1):
            raise ValueError(f"Unexpected frames after {len(expected) * loops}")
    print(f"{mode} {width}x{height}: {len(expected) * loops} matching frames")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("exe", type=Path, help="evq-venus-replay executable")
    ap.add_argument("fixtures", type=Path, nargs="+", help="directory with decode.bin and reference.sha256")
    ap.add_argument("--mode", choices=("native", "venus"), default="venus")
    ap.add_argument("--loops", type=int, default=3)
    ap.add_argument("--gpu-output", choices=("copy", "async", "direct", "rebind"),
                    help="use evq-venus-gpu-replay with an independent graphics consumer")
    args = ap.parse_args()
    if args.gpu_output:
        if args.gpu_output == "rebind" and args.loops < 3:
            ap.error("rebind needs three or more loops")
        os.environ["EVQ_REPLAY_OUTPUT"] = args.gpu_output
    elif os.environ.get("EVQ_REPLAY_OUTPUT"):
        ap.error("use --gpu-output explicitly instead of EVQ_REPLAY_OUTPUT")
    if not 1 <= args.loops <= 1000:
        ap.error("Use 1 to 1000 loops")
    with tempfile.TemporaryDirectory() as tmp:
        for fixture in args.fixtures:
            modes = ("deferred-" + args.mode,) if args.gpu_output else (args.mode, "deferred-" + args.mode)
            for mode in modes:
                run(args.exe.resolve(), mode, fixture, args.loops, Path(tmp) / "frames.nv12")


if __name__ == "__main__":
    main()
