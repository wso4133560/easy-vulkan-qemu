#!/usr/bin/env python3
"""Compile the texture adapter with the supplied NVENC headers, then check
rendered frames, a forced IDR and reuse of one texture. The optional source
quality test checks 600 pictures each with disabled and enabled controls,
throttling and mid-stream recovery. The optional refresh probe spans 1,500
pictures and a forced restart while a rolling refresh is active.
Requires Linux, an NVIDIA EGL device, FFmpeg, GL/EGL headers and a C compiler.
"""
from argparse import ArgumentParser
from pathlib import Path
import os
import subprocess
from tempfile import TemporaryDirectory


def verify(rgb, count=181):
    frame_bytes = 320 * 192 * 3
    if len(rgb) != count * frame_bytes:
        raise ValueError(f"decoded {len(rgb)} bytes, expected {count} RGB frames")
    palette = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 255)]
    worst = 0
    for i in range(count):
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
    print(f"PASS: {count} frames, {count * 4} quadrant samples, max channel error {worst}/255")


def main():
    cli = ArgumentParser(description=__doc__)
    cli.add_argument('overlay', type=Path)
    cli.add_argument('--nvcodec-include', required=True, type=Path)
    cli.add_argument('--cc', default='cc')
    cli.add_argument('--source-qp', action='store_true',
                     help='require the private quality overlay and dynamic constant-QP support')
    cli.add_argument('--qp-refresh', action='store_true',
                     help='require single-slice intra refresh in addition to source quality control')
    cli.add_argument('--latest', action='store_true',
                     help='open with a reserved texture and submit the other complete picture first')
    args = cli.parse_args()
    args.source_qp |= args.qp_refresh
    with TemporaryDirectory() as temp:
        exe = Path(temp) / 'test'
        subprocess.run([args.cc, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                        *(['-DEVQ_PROBE_SOURCE_QP'] if args.source_qp else []),
                        *(['-DEVQ_PROBE_LATEST'] if args.latest else []),
                        *(['-DEVQ_PROBE_REFRESH'] if args.qp_refresh else []),
                        '-isystem', args.nvcodec_include, '-I', args.overlay,
                        Path(__file__).with_name('probe.c'), args.overlay / 'evq_nvenc.c',
                        '-lEGL', '-lGL', '-ldl', '-o', exe], check=True)
        modes = ('off', 'normal', 'limited', 'restore') if args.source_qp else ('default',)
        if args.qp_refresh:
            modes += ('restart',)
        for mode in modes:
            env = os.environ.copy()
            if args.source_qp:
                env.update(EVQ_PROBE_MODE=mode, EVQ_SOURCE_QP='0' if mode == 'off' else '1')
            env['EVQ_QP_REFRESH'] = '1' if args.qp_refresh else '0'
            encoded = subprocess.check_output([exe], env=env, timeout=60)
            if args.qp_refresh and mode == 'normal':
                plain = subprocess.check_output(
                    [exe], env=dict(env, EVQ_QP_REFRESH='0'), timeout=60)
                if plain != encoded:
                    raise ValueError('unexpected change in normal output')
            # Keep original frame count across SPS and IDR boundaries.
            decoded = subprocess.check_output(
                ['ffmpeg', '-nostdin', '-v', 'error', '-xerror', '-f', 'h264', '-i', 'pipe:0',
                 '-vsync', '0', '-vf', 'scale=320:192:in_color_matrix=bt709:flags=neighbor',
                 '-pix_fmt', 'rgb24', '-f', 'rawvideo', 'pipe:1'], input=encoded, timeout=60)
            print(mode, end=' ')
            verify(decoded, 1500 if args.qp_refresh else 600 if args.source_qp else 181)
            del decoded


if __name__ == '__main__':
    main()
