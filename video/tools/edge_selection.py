"""Match 25 fps Edge selection jumps against decoder, Viz and window blit events."""
import argparse
from collections import defaultdict
import json
from pathlib import Path
import re

import venus_timeline as vt

SELECT = "VideoFrameCompositor::SetCurrentFrame"
RENDER = "VideoRendererImpl::Render"
DECODE = "MojoVideoDecoder::OnVideoFrameDecoded"
UPDATE = "VideoFrameCompositor::UpdateCurrentFrame"
DROP = "VideoFramesDropped"
BEGIN = "VideoFrameSubmitter::OnBeginFrame"
VIZ = "ExternalBeginFrameSource::OnBeginFrame"
PRESENT = "DCompPresenter::Present"
ENTITY = 'entity_extraction_service.mojom.Page'
READ = 'RasterImplementation::ReadbackImagePixels'
ARGB = 'RasterDecoderImpl::DoReadbackARGBImagePixelsINTERNAL'
COMMIT = 'DCLayerTree::CommitAndClearPendingOverlays'
CONTEXT = {ENTITY, READ, ARGB, COMMIT, PRESENT, 'DXGISwapChainImageBacking::Present',
           'RasterDecoderImpl::DoEndRasterCHROMIUM::Flush', 'ImplementationBase::WaitForCmd',
           'SkiaOutputSurfaceImplOnGpu::SwapBuffers'}
NAMES = CONTEXT | {SELECT, RENDER, DECODE, UPDATE, DROP, BEGIN, VIZ, PRESENT, "SendBeginFrameDecision",
         "SwapChainPresenter::ReallocateSwapChain", "Display::DrawAndSwap", "Swap throttled"}
MARK = re.compile(r"hold52-[12]-(play|ended)$")
WINDOW = 200000


def extract(trace):
    """Only emit numeric timing data and known event names. Discard urls and frame text."""
    def number(x):
        return x if type(x) is int else None

    # Chrome emits per-thread metadata in separate records. Use the
    # (process, thread) pair instead of relying on a globally unique TID.
    main = {(e['pid'], e['tid']) for e in trace if e.get('name') == 'thread_name'
            and e.get('args', {}).get('name') == 'CrGpuMain'}
    out = []
    for e in trace:
        name = e.get("name", "")
        a = e.get("args", {})
        if a.get('chrome_mojo_event_info', {}).get('watcher_notify_interface_tag') == ENTITY:
            name = ENTITY
        if name not in NAMES and not MARK.fullmatch(name):
            continue
        f = re.search(r"\btimestamp:\s*(-?\d+)", str(a.get("frame", "")))
        out.append(dict(name=name, ts=int(e["ts"]), us=int(e.get("dur", 0)),
                        pid=int(e["pid"]), tid=int(e["tid"]), pts=int(f[1]) if f else None,
                        lo=number(a.get("deadline_min")), hi=number(a.get("deadline_max")),
                        gpu_main=(e["pid"], e["tid"]) in main if main else None,
                        cpu_us=number(e.get("tdur")), count=number(a.get("count"))))
    return sorted(out, key=lambda x: x["ts"])


def paired(events, pid):
    """Find two-frame gaps in an uninterrupted play. Never cross a renderer or playback."""
    records = sorted((e for e in events if e['pid'] == pid), key=lambda e: e['ts'])
    selected = [e for e in records if e['name'] == SELECT and e.get("pts") is not None]
    ready = defaultdict(list)
    for e in records:
        if e['name'] == DECODE and e.get('pts') is not None:
            ready[e["pts"]].append(e['ts'])

    def deadline(s):
        hits = [e["lo"] for e in records if e['name'] == UPDATE and e['tid'] == s['tid']
                and e['ts'] <= s['ts'] <= e['ts'] + e['us'] and e.get('lo') is not None]
        return hits[0] if len(hits) == 1 else None

    pairs = []
    for a, b in zip(selected, selected[1:]):
        if b['pts'] - a['pts'] != 120000 or b['tid'] != a['tid']:
            continue
        left, right = a['ts'], b['ts']
        pts = [a['pts'] + 40000, a['pts'] + 80000]
        leads = [left-ready[p][0] if len(ready[p]) == 1 else None for p in pts]
        render = [e for e in records if e['name'] == RENDER and left < e['ts'] <= right]
        skipped = [e for e in render if e.get('pts') in pts]
        chosen = [e for e in render if e.get('pts') == b['pts'] and e['tid'] == b['tid']
                  and right - e['ts'] <= 5000]
        drops = [e for e in records if e['name'] == DROP and e.get('count') == 2
                 and abs(e['ts'] - right) <= 5000]
        x, y = deadline(a), deadline(b)
        pairs.append(dict(before_pts_us=a['pts'], after_pts_us=b['pts'], at_us=right,
                          decoded_leads_us=leads, ready_before_previous=all(
                              z is not None and z > 0 for z in leads),
                          confirmed=not skipped and len(chosen) == 1 and len(drops) == 1,
                          selected_gap_us=right-left,
                          deadline_step_us=None if x is None or y is None else y-x,
                          notification_offset_us=drops[0]['ts']-right if len(drops)==1 else None))
    return pairs


def windows(events, pid, lo, hi):
    """Clip to the observation window. Match only uniquely enclosing same-process presents."""
    if hi <= lo:
        raise ValueError("empty observation window")
    spans = [e for e in events if e['pid'] == pid and e['start'] < hi and e['end'] > lo]
    presents = [e for e in spans if e['stage'] == 'present']
    groups = defaultdict(lambda: dict(map=[], present=[]))
    for m in spans:
        if m['stage'] != 'blt-wait':
            continue
        enclosing = [p for p in presents if p['start'] <= m['start'] and p['end'] >= m['end']]
        if len(enclosing) != 1:
            continue
        group = groups[f"{m['info']}x{m['aux']}"]
        for key, item in [('map', m), ('present', enclosing[0])]:
            group[key].append((max(lo, item['start']), min(hi, item['end'])))
    return {size: dict(count=len(g['map']), map_us=vt.union_us(g['map']),
                       peak_map_us=max(b-a for a, b in g['map']),
                       present_us=vt.union_us(g['present'])) for size, g in groups.items()}


def slice_report(driver, pid, lo, hi):
    """Calculate CPU-visible occupancy. Present includes the nested map."""
    def occupied(stage):
        return vt.union_us([(max(e["start"], lo), min(e["end"], hi)) for e in driver
                            if e['stage'] == stage and e['pid'] == pid
                            and e['end'] > lo and e['start'] < hi])
    return dict(span_us=hi-lo, present_us=occupied("present"),
                map_us=occupied("blt-wait"), sizes=windows(driver, pid, lo, hi))


def unique(values):
    distinct = set(values)
    if len(distinct) != 1:
        raise ValueError('missing or ambiguous trace identity')
    return distinct.pop()


def readbacks(active, renderer, gpu, t, driver=None):
    """Keep ALL page readbacks, including ones with no subsequent drop."""
    readers = [e for e in active if e['pid'] == renderer and e['name'] == READ]
    handlers = [e for e in active if e['name'] == ENTITY and e['pid'] == renderer]
    result = []
    for e in readers:
        a, b = e['ts'], e['ts'] + e['us']
        nested = any(h['tid'] == e['tid'] and h['ts'] <= a and h['ts']+h['us'] >= b
                     for h in handlers)
        # Containment across two processes is temporal evidence only.
        spans = [q for q in active if q['name'] == ARGB and q['pid'] == gpu
                 and a <= q['ts'] and q['ts']+q['us'] <= b and q['us'] > 0]
        item = dict(start_us=a-t, end_us=b-t, read_us=b-a, in_page_handler=nested,
                    gpu_intervals=len(spans))
        if len(spans) == 1:
            q, = spans
            item.update(gpu_start_us=q['ts']-t, gpu_us=q['us'], gpu_cpu_us=q.get('cpu_us'),
                        gpu_main=q.get('gpu_main'))
            if driver:
                item['overlap'] = slice_report(driver, gpu, q['ts'], q['ts']+q['us'])
        result.append(item)
    return result


def blockers(active, renderer, gpu, t, driver=None):
    """Look for nested page readbacks and competing presents near each drop notice.

    The renderer and GPU traces share QPC. Cross-process overlap by itself
    does not imply a dependency. Only count a page read within its own
    interface handler on the same thread. Never sum nested durations.
    """
    names = {READ, ENTITY, 'ImplementationBase::WaitForCmd'}
    candidates = [e for e in active if e['name'] in CONTEXT and e['us'] > 0
                  and e['pid'] == (renderer if e['name'] in names else gpu)]
    found = []
    for d in active:
        if d['pid'] != renderer or d['name'] != DROP:
            continue
        at = d['ts']
        # Consider work overlapping the preceding observation window. Store
        # full durations separately from the overlap with the selection gap.
        prev = max((e['ts'] for e in active if e['pid'] == renderer and e['name'] == SELECT
                    and e['ts'] < at-5000), default=None)
        around = [e for e in candidates if e['ts'] < at and e['ts'] + e['us'] > at-WINDOW]
        work = {}
        for e in around:
            k = e['name']
            z = e['ts'] + e['us']
            overlap = max(0, min(at, z)-max(prev, e['ts'])) if prev is not None else None
            sample = dict(start_us=e['ts']-t, end_us=z-t, wall_us=e['us'], cpu_us=e.get('cpu_us'),
                          overlap_us=overlap)
            if k == READ:
                sample['in_page_handler'] = any(h['name'] == ENTITY and h['tid'] == e['tid']
                    and h['ts'] <= e['ts'] and h['ts']+h['us'] >= z for h in around)
            if k == ARGB and driver:
                sample['window_map_us'] = slice_report(driver, gpu, e['ts'], z)['map_us']
            if k not in work or (overlap or 0, e['us']) > (work[k]['overlap_us'] or 0, work[k]['wall_us']):
                work[k] = sample
        found.append(dict(at_us=at-t, count=d['count'], earlier_selection_us=prev-t if prev else None,
                          tasks=work))
    return found


def analyze(events, page, driver):
    gpu = unique(e["pid"] for e in events if e["name"] == "SendBeginFrameDecision")
    if driver and not any(e['stage'] == 'present' and e['pid'] == gpu for e in driver):
        raise ValueError("GPU PID not found in driver events")
    output = []
    for r in page['runs']:
        if (r.get('duration'), r.get('total'), r.get('ended')) != (6, 150, True):
            raise ValueError("expected complete 6 second 25 fps sample")
        key = 'hold52-%d-' % r['index']
        start, = [e for e in events if e['name'] == key+'play']
        stop, = [e for e in events if e['name'] == key+'ended' and e['pid'] == start['pid']]
        t = start['ts']
        err, offset = vt.clock(r)
        delta = t - round(r['playMs']*1000) - offset
        if abs(delta) > err + 1000 or stop['ts'] <= t:
            raise ValueError("inconsistent browser and guest clocks")
        active = [e for e in events if t <= e['ts'] < stop['ts']]
        selected = [e for e in active if e['pid'] == start['pid'] and e['name'] == SELECT]
        if not selected or selected[-1]['pts'] is None or selected[-1]['pts'] < 5800000:
            raise ValueError("incomplete selection history")
        jumps = paired(active, start['pid'])
        blits = [e for e in driver if e['pid'] == gpu and e['stage'] == 'blt-wait'
                 and t <= e['start'] < stop['ts']]
        for item in jumps:
            hi = item['at_us']
            lo = max(t, hi-WINDOW)
            item['from_play_us'] = hi-t
            if blits:
                item['window'] = slice_report(driver, gpu, lo, hi)
                # A local control of equal length, ending at the start of this window.
                previous = 2*lo-hi
                if previous >= t and not any(previous < j["at_us"] <= lo for j in jumps):
                    item['previous'] = slice_report(driver, gpu, previous, lo)
            begins = [e['ts'] for e in active if e['name'] == BEGIN
                      and e['pid'] == start['pid'] and e['ts'] <= hi]
            item['begin_age_us'] = hi - max(begins) if begins else None
            for event, name, pid in [(VIZ, 'viz', gpu), (BEGIN, 'video', start['pid'])]:
                series = [e['ts'] for e in active if e['name']==event and e['pid']==pid
                          and lo <= e['ts'] <= hi]
                item[name+'_count'] = len(series)
                item[name+'_max_gap_us'] = max((b-a for a,b in zip(series, series[1:])),
                                                 default=None)
        context = blockers(active, start['pid'], gpu, t, driver if blits else None)
        reads = readbacks(active, start['pid'], gpu, t, driver if blits else None)
        output.append(dict(notices=context, readbacks=reads, map_coverage=len(blits), index=r['index'], page_drops=r['dropped'], selected=len(selected),
                           decoded=len({e.get('pts') for e in active if e['name']==DECODE
                                        and e['pid']==start['pid'] and e.get('pts') is not None}),
                           trace_drops=sum(e['count'] for e in active if e['name']==DROP
                                           and e['pid']==start['pid']), play_qpc_us=t,
                           half_rtt_us=err, clock_delta_us=delta, jumps=jumps))
    return output


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('trace', type=Path)
    cli.add_argument('page', type=Path)
    cli.add_argument('avt', type=Path, nargs='?', help='optional driver trace')
    cli.add_argument('--numeric', type=Path, help='write filtered timing events')
    args = cli.parse_args()
    raw = json.loads(args.trace.read_bytes())
    ev = extract(raw['traceEvents']) if isinstance(raw, dict) else raw
    report = analyze(ev, json.loads(args.page.read_bytes()), vt.events(args.avt.read_bytes()) if args.avt else [])
    if args.numeric:
        with args.numeric.open('x') as f:
            json.dump(ev, f, separators=(',', ':'))
    print(json.dumps(report, indent=2))
