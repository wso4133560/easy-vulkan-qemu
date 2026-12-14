"""Analyze Edge ARGB readback with matching guest DDI and calibrated Venus markers.

This tool is for traces of the 25 fps short clip, not a playback benchmark.
Map and the GPU intervals overlap. A map-to-unmap interval is a bound on the
caller's processing of the mapped data, not a timer around a conversion routine.
"""
import argparse
import csv
import json
import re
from pathlib import Path

import edge_selection as edge
import venus_copy_clock as clock
import venus_timeline as vt


def match_stages(rows, pid, tid, start, end):
    """Join a single fresh staging texture by PID, TID and opaque ID, never address."""
    available = [x for x in rows if x['pid'] == pid and x['thread'] == tid
                 and start <= x['start'] <= x['end'] <= end]
    mapped = clock.unique([x for x in available if x['stage'] == 'stage-map'
                           and x['info'] > 1 and x['aux'] > 1 and x['view']], 'image map')
    chain = []
    for kind in ('create', 'copy', 'map', 'unmap'):
        event = clock.unique([x for x in available if x['stage'] == 'stage-'+kind
                              and x['view'] == mapped['view']], kind)
        if any(event[f] != mapped[f] for f in ('info', 'aux', 'session', 'seq')) or event['seq']:
            raise ValueError('unexpected format, dimensions or subresource')
        if chain and chain[-1]['end'] > event['start']:
            raise ValueError('staging operations out of order')
        chain.append(event)
    if any(x['stage'] == 'stage-map-failed' and x['view'] == mapped['view'] for x in available):
        raise ValueError('failed or retried map')
    return chain


def partition(chain, stamps, offset, radius):
    """Partition the Map wall time. Clock offsets, error and raw markers use ns."""
    create, copy, mapped, unmap = chain
    costs = split_map(copy, mapped, stamps, offset, radius)
    costs.pop("slot")
    return dict(dxgi_format=mapped['session'], create_us=create['us'],
                mapped_interval_us=unmap['start']-mapped['end'], unmap_us=unmap['us'], **costs)


def split_map(copy, mapped, stamps, offset, radius):
    """Clip each calibrated boundary to Map. Use the full copy only as a separate metric."""
    start = mapped['start']*1000 + offset
    end = mapped['end']*1000 + offset
    earliest = copy['start']*1000 + offset - radius
    mark = clock.unique([s for s in stamps if s['kind'] in (1, 2)
                         and (s['width'], s['height']) == (mapped['info'], mapped['aux'])
                         and earliest <= s['record'] <= s['submit'] <= end+radius], 'matching copy')
    top, prev, done = clock.calibrate(mark)
    tolerance = radius + mark['error'] + (mapped['us']+9)//10
    if (top < mark['submit']-mark['error'] or done > end+tolerance
            or mark['ret'] < mark['submit'] or mark['ret'] > end+tolerance):
        raise ValueError('inconsistent submission or GPU completion')
    # Clip to Map only. A previously issued copy may already be in flight.
    cuts = [start]
    for t in (mark['record'], mark['submit'], top, prev, done, end):
        cuts.append(min(end, max(cuts[-1], t)))
    names = ('pre_record_us', 'record_to_submit_us', 'submit_to_top_us',
             'prior_work_us', 'copy_in_map_us', 'post_gpu_us')
    parts = {name: (b-a)/1000 for name, a, b in zip(names, cuts, cuts[1:])}
    return dict(serial=mark['serial'], slot=mark.get('slot'), width=mapped['info'],
                height=mapped['aux'], copy_call_us=copy['us'], map_us=mapped['us'],
                gpu_copy_us=(done-prev)/1000, uncertainty_us=tolerance/1000, **parts)


def anchors(data, bar, clocks):
    """Exclude backdated command history and reject clock samples from another run."""
    count = vt.HEADER.unpack_from(data)[1]
    known = set()
    for row in clocks:
        if int(row['bar']) != bar:
            continue
        i = int(row['index'])
        if i in known or not 0 <= i < count:
            raise ValueError('invalid clock index')
        known.add(i)
        x = vt.EVENT.unpack_from(data, vt.HEADER.size+i*vt.EVENT.size)
        if int(row['qpc_us']) != x[1]:
            raise ValueError('clock sample does not match the captured event')
        if x[2] <= 56 or 77 <= x[2] <= 81:
            yield x[1], int(row['before_ns']), int(row['after_ns'])


def analyze(events, page, data, bar, clocks, lines):
    """Report every uniquely matched main-thread ARGB readback, including no-drop cases."""
    driver = vt.events(data)
    events = sorted(events, key=lambda e: e['ts'])
    plays = edge.analyze(events, page, driver)
    samples = list(anchors(data, bar, clocks))
    host = edge.unique(m[1] for line in lines if (m := re.search(
        r'virgl_render_server\[(\d+)\]: vkr: VIDEO-EVIDENCE decode_cmds=', line)))
    gpu = edge.unique(e['pid'] for e in events if e['name'] == 'SendBeginFrameDecision')
    stamps = list(clock.records(lines, {host}, 'stamp'))
    slow = [(x['start'], x['end']) for x in clock.records(lines, {host}, 'slow')
            if x['op'] == 'graphics']
    result = []
    for play in plays:
        for read in play['readbacks']:
            if read.get('gpu_main') is not True or read['gpu_intervals'] != 1:
                raise ValueError('ambiguous GPU readback')
            t = play['play_qpc_us']
            a = t + read['gpu_start_us']
            b = a + read['gpu_us']
            raw = clock.unique([e for e in events if e['name'] == edge.ARGB
                                and e['pid'] == gpu and e['ts'] == a], 'browser ARGB task')
            chain = match_stages(driver, gpu, raw['tid'], a, b)
            offset, radius, count = clock.bracket(samples, chain[2]['start'])
            costs = partition(chain, stamps, offset, radius)
            # Pipe creation can run on several threads. Take the union, not the sum.
            def occupied(x, y):
                return clock.overlap(slow, x*1000+offset, y*1000+offset)/1000
            result.append(dict(play=play['index'], entity=read['in_page_handler'], host_pid=int(host),
                gpu_pid=gpu, thread=raw['tid'], view=chain[0]['view'], anchors=count,
                from_play_us=a-t, renderer_us=read['read_us'], argb_us=b-a,
                thread_cpu_us=read['gpu_cpu_us'], before_create_us=chain[0]['start']-a,
                after_unmap_us=b-chain[-1]['end'], graphics_overlap_us=occupied(a, b),
                graphics_in_map_us=occupied(chain[2]['start'], chain[2]['end']),
                present_overlap_us=read['overlap']['present_us'],
                drops_nearby=sum(n['count'] for n in play['notices']
                                 if a-t <= n['at_us'] < b-t+40000),
                decoded=play['decoded'], dropped=play['page_drops'], **costs))
    return result


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    for name in ('trace', 'page', 'avt', 'clock', 'server'):
        cli.add_argument(name, type=Path)
    cli.add_argument('--bar', type=int, default=0)
    args = cli.parse_args()
    raw = json.loads(args.trace.read_bytes())
    numeric = edge.extract(raw['traceEvents']) if isinstance(raw, dict) else raw
    with args.clock.open(newline='') as f:
        result = analyze(numeric, json.loads(args.page.read_bytes()), args.avt.read_bytes(),
                         args.bar, csv.DictReader(f), args.server.read_bytes().decode(
                             'utf-8', errors='replace').splitlines())
    print(json.dumps(result, indent=2, allow_nan=False))


if __name__ == '__main__':
    main()
