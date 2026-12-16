#!/usr/bin/env python3
"""Compile the texture adapter with the supplied NVENC headers, then check
181 rendered frames including a forced IDR and a reuse of the same texture.
Requires Linux, an NVIDIA EGL device, FFmpeg, GL/EGL headers and a C compiler.
"""
from argparse import ArgumentParser
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory


def verify(rgb):
    frame_bytes = 320 * 192 * 3
    if len(rgb) != 181 * frame_bytes:
        raise ValueError(f"decoded {len(rgb)} bytes, expected 181 RGB frames")
    palette = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 255)]
    worst = 0
    for i in range(181):
        for k in range(4):
            x = 80 + (k % 2) * 160
            y = 48 + (k // 2) * 96
            p = i * frame_bytes + (y * 320 + x) * 3
            expected = palette[(k + i) % 4]
            observed = tuple(rgb[p:p + 3])
            error = max(abs(a - b) for a, b in zip(expected, observed))
            if error > 12:
                raise ValueError(f"frame {i}, quadrant {k}: {observed} != {expected}")
            worst = max(worst, error)
    print(f"PASS: 181 frames, 724 quadrant samples, max channel error {worst}/255")


def main():
    cli = ArgumentParser(description=__doc__)
    cli.add_argument('overlay', type=Path)
    cli.add_argument('--nvcodec-include', required=True, type=Path)
    cli.add_argument('--cc', default='cc')
    args = cli.parse_args()
    with TemporaryDirectory() as temp:
        exe = Path(temp) / 'test'
        subprocess.run([args.cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                        '-isystem', args.nvcodec_include, '-I', args.overlay,
                        Path(__file__).with_name('probe.c'), args.overlay / 'evq_nvenc.c',
                        '-lEGL', '-lGL', '-ldl', '-o', exe], check=True)
        encoded = subprocess.check_output([exe], timeout=60)
        # Keep original frame count across SPS and IDR boundaries.
        decoded = subprocess.check_output(
            ['ffmpeg', '-nostdin', '-v', 'error', '-xerror', '-f', 'h264', '-i', 'pipe:0',
             '-vsync', '0', '-vf', 'scale=in_color_matrix=bt709',
             '-pix_fmt', 'rgb24', '-f', 'rawvideo', 'pipe:1'], input=encoded, timeout=60)
        verify(decoded)


if __name__ == '__main__':
    main()
