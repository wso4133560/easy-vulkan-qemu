"""Verify one Workbench recording of the 1024x768 desktop and scene.exe window."""
import csv
import json
from pathlib import Path
import re
import subprocess
import sys


def require(value, message):
    if not value:
        raise ValueError(message)


def verify(folder):
    log = (folder / 'record.txt').read_text(encoding='utf-8')
    host = (folder / 'renderer.log').read_text(encoding='utf-8-sig')
    guest = (folder / 'guest.log').read_text(encoding='utf-8-sig')
    require('DXGI_PRESENT count=80' in guest and 'SCENE_RESULT=0' in guest, 'missing guest result')
    require('source=dwm' in host and 'device=AMD Radeon 780M' in host, 'missing DWM device')
    require('FAIL!' not in log and 'PASS   : VmConsoleTests::recordLiveAmf()' in log, 'record test failed')
    gpu, uploads = map(int, re.search(r'GPU texture updates (\d+) RFB uploads (\d+)', log).groups())
    require(gpu > 10 and uploads == 0, 'recording used raw fallback or too few texture updates')
    encoder = int(re.search(r'AMF PID (\d+)', log)[1])
    renderer = int(re.search(r'MEDIA pid=(\d+)', host)[1])
    with (folder / 'gpu.csv').open(encoding='utf-8-sig', newline='') as stream:
        rows = list(csv.DictReader(stream))

    def peak(pid, engine):
        values = [float(r['CookedValue']) for r in rows if r['InstanceName'].startswith(f'pid_{pid}_')
                  and f'_engtype_{engine}' in r['InstanceName'].lower()]
        require(values and max(values) > 0, f'no {engine} samples for PID {pid}')
        return round(max(values), 3)

    movie = folder / 'desktop.mp4'
    info = json.loads(subprocess.check_output(['ffprobe', '-v', 'error', '-select_streams', 'v:0',
        '-show_streams', '-of', 'json', movie]))['streams'][0]
    require((info['codec_name'], info['width'], info['height']) == ('h264', 1024, 768), 'wrong format')
    # Decode all packets. Inspect a strip through each pair of quadrants.
    data = subprocess.check_output(['ffmpeg', '-nostdin', '-v', 'error', '-xerror', '-i', movie,
        '-vf', 'crop=256:256:80:80,scale=256:2:flags=neighbor', '-fps_mode', 'passthrough',
        '-pix_fmt', 'rgb24', '-f', 'rawvideo', '-'])
    stride = 256 * 2 * 3
    require(len(data) == int(info['nb_frames']) * stride, 'truncated video')
    edges = []
    for start in range(0, len(data), stride):
        def color(x, y):
            offset = start + (y*256+x)*3
            return tuple(v > 127 for v in data[offset:offset+3])
        if (color(96, 0), color(192, 0), color(96, 1), color(192, 1)) != (
                (1, 1, 0), (0, 1, 0), (1, 0, 0), (0, 0, 0)):
            continue
        edge = sum(color(x, 0) == (0, 0, 1) for x in range(64))
        edges.append(round(edge/4))
    require(len(set(edges)) >= 8, 'missing moving edge')
    return dict(renderer_pid=renderer, encoder_pid=encoder, gpu_updates=gpu, raw_uploads=uploads,
                decoded_frames=len(data)//stride, seconds=float(info['duration']), edge_positions=len(set(edges)),
                renderer_3d_peak=peak(renderer, '3d'), encoder_video_peak=peak(encoder, 'video codec'))


if __name__ == '__main__':
    print(json.dumps(verify(Path(sys.argv[1])), indent=2))
