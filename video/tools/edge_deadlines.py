"""Join Viz swap acknowledgements to video deadlines in a Chromium trace.

No address, title, URL, command line, or arbitrary trace argument is exported.
Display trace IDs remain decimal strings to survive JSON/JavaScript round trips.
All timestamps are guest monotonic microseconds. This is not a scan-out trace.
"""
import argparse
from collections import defaultdict
import json
from pathlib import Path

import edge_producer as producer
import edge_selection as es
import venus_timeline as vt

STEPS = dict(STEP_SEND_BUFFER_SWAP="send", STEP_BUFFER_SWAP_POST_SUBMIT="post",
             STEP_FINISH_BUFFER_SWAP="finish", STEP_SWAP_BUFFERS_ACK="ack")
VSYNC_SOURCE = "components/viz/service/frame_sinks/external_begin_frame_source_win.cc"


def extract(trace):
    """Keep the evidence required to audit both positive and negative cases."""
    media = es.extract(trace)
    gpu = es.unique(e['pid'] for e in media if e['name'] == 'SendBeginFrameDecision')
    out = []
    for e in trace:
        if e.get("pid") != gpu:
            continue
        a = e.get("args", {})
        name = e.get("name")
        row = dict(pid=gpu, tid=e['tid'], ts=e['ts'], us=e.get('dur', 0))
        if name == 'Graphics.Pipeline':
            q = a.get('chrome_graphics_pipeline', {})
            key = q.get('display_trace_id')
            if q.get('step') not in STEPS or type(key) is not int or not key:
                continue
            row.update(kind=STEPS[q['step']], display=str(key))
        elif (name == "ThreadControllerImpl::RunTask" and a.get("src_func") == "OnVSync"
              and a.get("src_file", "").replace("\\", "/").endswith(VSYNC_SOURCE)):
            row.update(kind="tick")
        elif name == "Swap throttled":
            if not all(type(a.get(k)) is int for k in ("pending_swaps", "max_pending_swaps")):
                continue
            row.update(kind="full", pending=a["pending_swaps"], limit=a["max_pending_swaps"])
        elif name == es.VIZ:
            q = a.get("begin_frame_args", {})
            if not all(type(q.get(k)) is int for k in ("frame_time_us", "interval_delta_us")):
                continue
            row.update(kind="frame", frame=q["frame_time_us"], interval=q["interval_delta_us"])
        else:
            continue
        out.append(row)
    return dict(media=media, viz=sorted(out, key=lambda x: x['ts']))


def contains(parent, child):
    return (parent['pid'] == child['pid'] and parent['tid'] == child['tid']
            and parent['ts'] <= child['ts'] < parent['ts'] + parent['us'])


def single(rows):
    items = list(rows)
    return items[0] if len(items) == 1 else None


def swap_chains(viz, gpu, driver):
    """Never repair a missing display id with a nearest-timestamp guess."""
    groups = defaultdict(lambda: defaultdict(list))
    other = defaultdict(list)
    for e in viz:
        if e['pid'] != gpu:
            continue
        if e['kind'] in STEPS.values():
            groups[e['display']][e['kind']].append(e)
        else:
            other[e['kind']].append(e)
    frames = other['frame']
    sent = {f['ts']: [] for f in frames}
    by_ts = defaultdict(int)
    for frame in frames:
        by_ts[frame['ts']] += 1
    chains = []
    for display, steps in groups.items():
        s, p, f, a = [single(steps[k]) for k in ('send', 'post', 'finish', 'ack')]
        if not all((s, p, f, a)) or s['tid'] != a['tid'] or p['tid'] != f['tid']:
            continue
        lo, hi = s['ts'], a['ts']
        if not lo <= p['ts'] <= f['ts'] <= hi or hi <= lo:
            continue

        def inside(e):
            return e['tid'] == s['tid'] and lo <= e['ts'] < hi

        # The Windows source can deliver one BeginFrame while busy. Count
        # only subsequent tick tasks that did not themselves issue a frame.
        ticks = [x for x in other['tick'] if inside(x) and x['ts'] + x['us'] <= hi]
        suppressed = [x for x in ticks if x['us'] > 0 and not any(
            contains(x, y) for y in frames if lo <= y['ts'] < hi)]
        full = [x for x in other['full'] if inside(x) and x['pending'] >= x['limit'] > 0]
        resumed = single(y for y in frames if contains(a, y))
        if resumed and by_ts[resumed['ts']] != 1:
            resumed = None
        cost = None
        if driver:
            rows = [r for r in driver if r['pid'] == gpu and lo < r['end'] and r['start'] < hi]
            main = [r for r in rows if r['thread'] == p['tid']]
            cost = {k: producer.coverage(main, lo, hi, (k,)) for k in
                    ('backbuffer', 'producer-wait', 'blt-source', 'producer-submit')}
            cost['map_any_thread'] = producer.coverage(rows, lo, hi, ('blt-wait',))
            cost['foreground_union'] = producer.coverage(main, lo, hi,
                ('backbuffer', 'producer-wait', 'blt-source', 'producer-submit'))
        item = dict(display=display, tid=s['tid'], send=lo, ack=hi, ack_us=hi-lo,
                    to_post_us=p['ts']-lo, post_to_finish_us=f['ts']-p['ts'],
                    finish_to_ack_us=hi-f['ts'], ticks=len(ticks), no_begin=len(suppressed),
                    single_pending=any(x['limit'] == x['pending'] == 1 for x in full),
                    resumed_at=resumed['ts'] if resumed else None, cost_us=cost)
        chains.append(item)
        if resumed:
            sent[resumed['ts']].append(item)
    return sorted(chains, key=lambda x: x['send']), sent, len(groups)-len(chains)


def decisions(events, viz, gpu, renderer):
    """Join by deadline_min == frame_time + vsync, never by issue order."""
    frames = defaultdict(list)
    for f in viz:
        if f['pid'] == gpu and f['kind'] == 'frame' and f['interval'] > 0:
            frames[f['frame'] + f['interval']].append(f)
    tasks = [e for e in events if e['pid'] == renderer and e['name'] == es.BEGIN]
    updates = [e for e in events if e['pid'] == renderer and e['name'] == es.UPDATE]
    out = []
    for e in events:
        if e['pid'] != renderer or e['name'] != es.SELECT or e.get('pts') is None:
            continue
        u = single(x for x in updates if contains(x, e))
        b = single(x for x in tasks if u and contains(x, u))
        if u and (u.get('lo') is None or u.get('hi') is None or u['hi'] <= u['lo']):
            u = None
        f = single(x for x in frames[u['lo']] if x['ts'] <= b['ts']) if u and b else None
        out.append(dict(pts=e['pts'], at=e['ts'], tid=e['tid'], lo=u['lo'] if u else None,
                        width=u['hi']-u['lo'] if u else None, frame_at=f['ts'] if f else None,
                        video_begin=b['ts'] if b else None,
                        dispatch_us=b['ts']-f['ts'] if f else None))
    return out


def estimate(run, start, deadline, prior, width):
    """Approximate the deadline in media time, NOT an internal Edge timestamp.

    The play mark and playMs are consecutive in the diagnostic page. Bracket
    the deadline using two nearby currentTime samples. Reject stalls, seeks,
    non-1x motion and noisy anchors rather than extrapolating across them.
    """
    if deadline is None or not width or width <= 0:
        return None
    samples = []
    for a, pos, b, *_ in run.get("mediaClock", []):
        when = start + round(((a+b)/2-run['playMs'])*1000)
        if 0 < pos < run['duration'] and 0 <= b-a <= 2 and abs(when-deadline) <= 120000:
            samples.append((when, round(pos*1000000)))
    left = max((x for x in samples if x[0] <= deadline), default=None)
    right = min((x for x in samples if x[0] > deadline), default=None)
    if not left or not right:
        return None
    elapsed = right[0]-left[0]
    delta = right[1]-left[1]
    if delta <= 0 or abs(delta-elapsed) > 1000:
        return None
    media = left[1]+round((deadline-left[0])*delta/elapsed)
    # At 25 fps the next nominal frame after prior occupies [prior+40,prior+80).
    # At 1x playback Chromium uses half a frame (20ms) for its drift limit.
    frame = 40000
    intended = prior+frame
    drift = max(media-intended-frame, intended-media, 0)
    candidates = [intended+i*frame for i in range(4)]
    overlap = [max(0, min(media+width, x+frame)-max(media, x)) for x in candidates]
    return dict(media_us=media, next_drift_us=drift, excess_us=drift-frame//2,
                next_pts_us=intended, overlap_us=overlap, sample_span_us=elapsed,
                clock_residual_us=delta-elapsed)


def annotate(ds, run, start):
    for x, y in zip(ds, ds[1:]):
        if y['tid'] == x['tid'] and y['pts'] > x['pts'] and y['frame_at'] is not None:
            y['estimate'] = estimate(run, start, y['lo'], x['pts'], y['width'])


def analyze(filtered, page, driver=()):
    media, viz = filtered['media'], filtered['viz']
    gpu = es.unique(e['pid'] for e in media if e['name'] == 'SendBeginFrameDecision')
    if driver and not any(e['pid'] == gpu and e['stage'] == 'present' for e in driver):
        raise ValueError('wrong driver capture')
    result = []
    for play in es.analyze(media, page, driver):
        start = play['play_qpc_us']
        rid = es.unique(e['pid'] for e in media if e['name'] == f"hold52-{play['index']}-play")
        end, = [e['ts'] for e in media if e['pid'] == rid and
                e['name'] == f"hold52-{play['index']}-ended"]
        v = [e for e in viz if start <= e['ts'] < end]
        m = [e for e in media if start <= e['ts'] < end]
        chains, sent, rejected = swap_chains(v, gpu, driver)
        ds = decisions(m, v, gpu, rid)
        run, = [r for r in page['runs'] if r['index'] == play['index']]
        annotate(ds, run, start)
        for choice in ds:
            chain = single(sent.get(choice['frame_at'], []))
            choice['display'] = chain['display'] if chain else None
        jumps = []
        for j in play['jumps']:
            pos = single(i for i, d in enumerate(ds) if d['at'] == j['at_us'])
            if pos is None or not pos:
                continue
            b, c = ds[pos-1:pos+1]
            a = ds[pos-2] if pos >= 2 and ds[pos-2]['tid'] == b['tid'] else None
            before = b['lo']-a['lo'] if a and a['lo'] and b['lo'] else None
            after = c['lo']-b['lo'] if c['lo'] and b['lo'] else None
            jumps.append(dict(confirmed=j['confirmed'], pts=[b['pts'], c['pts']],
                              ready=j['ready_before_previous'], leads_us=j['decoded_leads_us'],
                              previous_step_us=before, deadline_step_us=after,
                              pts_minus_step_us=c['pts']-b['pts']-after if after else None,
                              choices=[b, c]))
        result.append(dict(index=play['index'], start=start, page_drops=play['page_drops'],
                           trace_drops=play['trace_drops'], selected=len(ds),
                           linked=sum(x['frame_at'] is not None for x in ds),
                           via_ack=sum(x['display'] is not None for x in ds),
                           vsync_us=sorted({e['interval'] for e in v if
                                            e['kind'] == 'frame' and e['pid'] == gpu}),
                           unmatched_swaps=rejected, swaps=chains, choices=ds, jumps=jumps))
    return result


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('trace', type=Path)
    ap.add_argument('page', type=Path)
    ap.add_argument('driver', type=Path, nargs='?')
    ap.add_argument('--numeric', type=Path)
    args = ap.parse_args()
    data = json.loads(args.trace.read_bytes())
    if 'traceEvents' in data:
        data = extract(data['traceEvents'])
    if args.numeric:
        with args.numeric.open('x', encoding='utf8') as stream:
            json.dump(data, stream, separators=(',', ':'))
    print(json.dumps(analyze(data, json.loads(args.page.read_bytes()),
                             vt.events(args.driver.read_bytes()) if args.driver else []), indent=2))
