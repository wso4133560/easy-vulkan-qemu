"""Summarize three independent scene.cmd pace runs for each Workbench version."""
import csv
import json
import math
from pathlib import Path
import re
from statistics import median
import sys


def require(ok, detail):
    if not ok:
        raise ValueError(detail)


def samples(text, label):
    match = re.search(label + r' QList\(([\d, ]+)\)', text)
    require(match, 'missing ' + label)
    return [int(x) for x in match[1].split(',')]


def stats(values):
    return dict(median_ms=round(median(values)/1000, 2),
                p95_ms=round(sorted(values)[math.ceil(.95*len(values))-1]/1000, 2))


def check(folder):
    guest = (folder / 'guest.log').read_text(encoding='utf-8-sig')
    host = (folder / 'renderer.log').read_text(encoding='utf-8-sig')
    pid = int(re.search(r'MEDIA pid=(\d+) AMD 1002:15bf', host)[1])
    require('source=dwm' in host and 'size=1024x768' in host and 'failed=1' not in host
            and 'LAB reject' not in host, 'renderer failure')
    runs = [run for run in guest.split('SCENE_PROBE ')[1:] if run.startswith('pace')]
    require(len(runs) == 3, 'expected three trials')
    scenes = re.findall(r'LAB ctx=(\d+) app=scene.exe', host)
    require(len(scenes) >= 3, 'missing scene contexts')
    rows, intervals, responses = [], [], []
    for number, (context, run) in enumerate(zip(scenes, runs), 1):
        block = run.split('SCENE_RESULT=')[0]
        require('PACE inputs=24' in block and re.search(r'^SCENE_RESULT=0\s*$', run, re.M)
                and 'adapter=1af4:1050' in block,
                'incomplete guest run')
        require(f'LAB ctx={context} device=AMD Radeon 780M' in host and
                re.search(rf'LAB ctx={context} completed_submits=\d+ failed=0', host),
                'missing AMD submit results')
        elapsed = float(re.search(r'PACE motion=360 ms=([\d.]+)', block)[1])
        test = (folder / f'run{number}.txt').read_text(encoding='utf-8-sig')
        require('PASS   : VmConsoleTests::measureWindowsVenusPacing()' in test, 'console failed')
        times, latency = samples(test, 'change_us'), samples(test, 'response_us')
        gaps = [b-a for a, b in zip(times, times[1:])]
        require(10 < len(times) <= 360 and min(gaps) > 0 and len(latency) == 24 and min(latency) > 0,
                'invalid probe sample counts or timestamps')
        with (folder / f'run{number}.csv').open(encoding='utf-8-sig', newline='') as stream:
            gpu = [float(r['Percent']) for r in csv.DictReader(stream)
                   if r['InstanceName'].startswith(f'pid_{pid}_') and r['InstanceName'].endswith('_engtype_3d')]
        require(gpu and max(gpu)>0, 'no matching GPU engine activity')
        rows.append(dict(guest_fps=round(360000/elapsed, 2), changes=len(times),
                         observed_hz=round(1e6*len(gaps)/sum(gaps), 2),
                         gpu_peak=round(max(gpu), 3), **stats(latency)))
        intervals.extend(gaps)
        responses.extend(latency)
    result = dict(pid=pid, trials=rows, input_to_texture=stats(responses), change_interval=stats(intervals))
    if folder.name == 'after':
        fences = [tuple(map(int, match)) for match in re.findall(
            r'VIEW fences submitted=(\d+) ready=(\d+) waited=(\d+) peak=(\d+) frames=(\d+) '
            r'peak_frames=(\d+) skipped=(\d+)', host)]
        require(fences and all(n == ready+waited and 0 <= depth <= peak <= 4 and frames <= n
                               for n, ready, waited, peak, frames, depth, skipped in fences),
                'invalid or missing fence counts')
        result['queue'] = dict(peak=max(f[3] for f in fences), peak_frames=max(f[5] for f in fences),
                               waits=sum(f[2] for f in fences), skipped=sum(f[6] for f in fences))
    return result


if __name__ == '__main__':
    print(json.dumps({name: check(Path(sys.argv[1])/name) for name in ('before', 'after')}, indent=2))
