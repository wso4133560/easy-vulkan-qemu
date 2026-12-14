"""Join Edge startup tasks and CSwitch/ReadyThread using guest QPC microseconds.

Report elapsed time separately for each thread. Nested GPU task durations
must never be summed. Unobserved wakeups do not prove scheduler contention.
"""
import argparse
from collections import defaultdict
import csv
import json
from pathlib import Path


def slices(rows):
    """Use observed transitions only. Inputs are (qpc_us, event, OldThreadState)."""
    start = kind = last = None
    for t, event, state in rows:
        if last is not None and t < last:
            raise ValueError('scheduler events out of order')
        last = t
        if event == 'ready':
            if kind == 'blocked':
                yield start, t, 'wait'
                start, kind = t, 'ready'
            continue
        if event == 'out':
            if kind == 'run':
                yield start, t, kind
            start, kind = t, 'ready' if state in (1, 3, 7) else 'blocked'
        elif event == 'in':
            if kind == 'ready':
                yield start, t, kind
            start, kind = t, 'run'
        else:
            raise ValueError('unexpected scheduler event')


def totals(parts, lo, hi):
    out = dict(run=0, wait=0, ready=0, longest_ready=0, longest_wait=0)
    for a, b, kind in parts:
        dt = min(hi,b) - max(lo,a)
        if dt <= 0:
            continue
        out[kind] += dt
        if kind in ('wait','ready'):
            key = 'longest_' + kind
            out[key] = max(out[key], dt)
    out['unknown'] = hi - lo - out['run'] - out['wait'] - out['ready']
    if out['unknown'] < 0 or hi <= lo:
        raise ValueError('invalid coverage')
    return out


def windows(run, play):
    """Select callback intervals with a drop increment or a gap of at least two 25 Hz frames."""
    clock = run['mediaClock']
    for a,b in zip(clock, clock[1:]):
        lost = b[4] - a[4]
        if lost < 0 or b[0] <= a[0]:
            raise ValueError('non-monotonic page counters')
        if lost or b[0] - a[0] >= 80:
            yield (play + round((a[0]-run['playMs'])*1000),
                   play + round((b[0]-run['playMs'])*1000), a[1], b[1], lost)


def analyze(events, run, sched):
    mark, = [e for e in events if e['name'] == 'hold52-1-play']
    play = mark['ts']
    gpu, = {e['pid'] for e in events if e['name'] == 'SendBeginFrameDecision'}
    wanted = ('CrGpuMain','VizCompositorThread','GpuVSyncThread','VideoFrameCompositor')
    tids = {mark['tid']:'CrRendererMain'}
    for name in wanted:
        matches = {e['tid'] for e in events if e['name']=='thread_name'
                   and e['args']['name']==name and (name=='VideoFrameCompositor' or e['pid']==gpu)}
        if not matches and name == 'GpuVSyncThread':
            continue
        if len(matches) != 1:
            raise ValueError('missing or ambiguous '+name)
        tids[matches.pop()] = name
    rows = defaultdict(list)
    for row in sched:
        tid = int(row['tid'])
        if tid in tids:
            rows[tid].append((int(row['qpc_us']), row['event'], int(row['state'])))
    parts = {k:list(slices(sorted(rows[k],key=lambda x:x[0]))) for k in tids}
    spans = []
    names = ('DCompPresenter::Present', 'SwapChainPresenter::ReallocateSwapChain',
             'CommandBuffer::Flush', 'RasterImplementation::ReadbackImagePixels',
             'RasterDecoderImpl::DoEndRasterCHROMIUM::Flush',
             'RasterDecoderImpl::DoReadbackARGBImagePixelsINTERNAL',
             'SkiaOutputSurfaceImplOnGpu::FinishPaintRenderPass','SimpleWatcher::OnHandleReady')
    stop = play + round((run['mediaClock'][-1][0]-run['playMs'])*1000)
    threads = {name:totals(parts[tid],play,stop) for tid,name in tids.items()}
    if any(d['unknown']==stop-play for d in threads.values()):
        raise ValueError('scheduler coverage missing')
    first = {}
    for e in events:
        if e['name'] not in names or not play <= e['ts'] < stop or 'dur' not in e:
            continue
        interface = e.get('args',{}).get('chrome_mojo_event_info',{}).get('watcher_notify_interface_tag')
        if e['name']=='SimpleWatcher::OnHandleReady' and not interface:
            continue
        name = interface or e['name']
        if e['tid'] not in tids:
            continue
        item = first.setdefault(name,dict(count=0,max_us=0))
        item['count'] += 1
        item['max_us'] = max(item['max_us'],e['dur'])
        if e['dur'] < 3000:
            continue
        spans.append(dict(name=name, tid=e['tid'],
                          start_us=e['ts']-play, duration_us=e['dur']))
    output = []
    for lo, hi, a, b, lost in windows(run,play):
        data = {name:totals(parts[tid],lo,hi) for tid,name in tids.items()}
        if any(d['unknown']==hi-lo for d in data.values()):
            raise ValueError('scheduler coverage missing')
        tasks = [s for s in spans if s['start_us']<hi-play and
                 s['start_us']+s['duration_us']>lo-play]
        output.append(dict(media_s=[a,b], drops=lost, from_play_us=lo-play, gap_us=hi-lo,
                           threads_us=data, overlapping_tasks=sorted(tasks,key=lambda s:s['start_us'])))
    return dict(play_qpc_us=play, tids=tids, first_drops=run['dropped'],
                first_tasks=first, threads_us=threads, intervals=output)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    for f in ['trace','page','scheduler']:
        p.add_argument(f,type=Path)
    args = p.parse_args()
    with args.scheduler.open(newline='') as f:
        result = analyze(json.loads(args.trace.read_bytes())['traceEvents'],
                         json.loads(args.page.read_bytes())['runs'][0], csv.DictReader(f))
    print(json.dumps(result,indent=2))
