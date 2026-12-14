"""Correlate real plane preparation, shared-window bursts and browser selection.

Input may be raw Chromium trace JSON or numeric data from edge_selection.
Only intervals on the same clock are compared. No image read time is inferred
from the start of a worker or a DWM history notification.
"""
import argparse
import json
from pathlib import Path

import edge_selection as es
import venus_timeline as vt
import window_producer as wp
import window_timing as wt


def coverage(rows, lo, hi, stages):
    if hi <= lo:
        raise ValueError("invalid time window")
    return vt.union_us([(max(lo, r['start']), min(hi, r['end'])) for r in rows
                        if r['stage'] in stages and r['start'] < hi and r['end'] > lo])


def first_plane(rows, start, stop):
    binds = sorted((x for x in rows if x['stage'] == 'plane-bind'
                    and start <= x['start'] < stop), key=lambda x: x['start'])
    if not binds:
        return None
    b = binds[0]
    own = [x for x in rows if x['pid'] == b['pid'] and x['view'] == b['view']
           and start <= x['start'] <= b['end']]
    view = min((x['start'] for x in own if x['stage'] == 'plane-view'), default=None)
    allocations = [x for x in own if x['stage'] == 'plane-allocate']
    if not allocations:
        return dict(bind_us=b['end']-b['start'], allocation='unobserved')
    if len(allocations) != 1:
        raise ValueError("ambiguous plane allocation")
    a, = allocations
    if a['session'] not in (0, 1, 2) or not b['view'] or a['end'] > b['end']:
        raise ValueError("ambiguous plane timing")
    if a['session'] == 2 and (view is None or a['start'] < view or a['thread'] == b['thread']):
        raise ValueError("invalid view-triggered preparation")
    return dict(allocation=('lazy', 'reader', 'view')[a['session']],
                allocation_us=a['end']-a['start'], layers=a['info'],
                view_to_bind_us=None if view is None else b['start']-view,
                lead_us=b['start']-a['end'], bind_us=b['end']-b['start'],
                other_thread=a['thread'] != b['thread'])


def window_cost(rows, lo, hi):
    stages = ('plane-bind', 'plane-allocate', 'backbuffer', 'window-image',
              'window-export', 'producer-wait', 'blt-wait')
    occupancy = {k: coverage(rows, lo, hi, (k,)) for k in stages}
    # Only top-level intervals are used in this union. The worker may be
    # busy on a different thread, and a map may be nested in a present.
    occupancy['foreground_union'] = coverage(
        rows, lo, hi, ('plane-bind', 'backbuffer', 'producer-wait', 'blt-source'))
    return occupancy


def startup(rows, lo, hi):
    window = [r for r in rows if lo <= r['start'] < hi]
    # Restrict the cost comparison to actual creation requests, including
    # zero-cost hits. Do not substitute the worker's background duration.
    requests = [r for r in window if r['stage'] == 'backbuffer']
    hits = [r for r in window if r['stage'] == 'spare-hit']
    for hit in hits:
        enclosing = [r for r in requests if r['thread'] == hit['thread']
                     and r['start'] <= hit['start'] <= hit['end'] <= r['end']
                     and (r['info'], r['aux']) == (hit['info'], hit['aux'])]
        if len(enclosing) != 1:
            raise ValueError("ambiguous spare hit")
    return dict(requests=len(requests), hits=len(hits),
                sizes=[[r['info'], r['aux'], r['start']-lo, r['end']-r['start']] for r in requests],
                cost_us=window_cost(rows, lo, hi))


def selection_spans(events, rows, renderer, lo, hi):
    """Keep both intervals around each selection, even if no frame was lost.

    A delayed choice may still select the next PTS. Counting only the last
    callback before a skip would then exclude most of the stall.
    """
    chosen = [e for e in events if e['pid'] == renderer and e['name'] == es.SELECT
              and lo <= e['ts'] < hi and e.get('pts') is not None]
    result = []
    for a, b, c in zip(chosen, chosen[1:], chosen[2:]):
        if not a['tid'] == b['tid'] == c['tid']:
            continue
        first, mid, end = a['ts'], b['ts'], c['ts']
        if not first < mid < end or not a['pts'] < b['pts'] < c['pts']:
            continue
        result.append(dict(pts_us=[e['pts'] for e in (a, b, c)],
                           qpc_us=[first, mid, end], steps_us=[mid-first, end-mid],
                           span_us=end-first, cost_us=window_cost(rows, first, end)))
    return result


def analyze(events, page, driver, route=None):
    playback = es.analyze(events, page, driver)
    gpu = es.unique(e['pid'] for e in events if e['name'] == 'SendBeginFrameDecision')
    rows = [r for r in driver if r['pid'] == gpu]
    chain = wp.collect(driver)
    if route is not None:
        wp.join(chain, route)
    for r in playback:
        t = r['play_qpc_us']
        renderer = es.unique(e['pid'] for e in events if e['ts'] == t and
                             e['name'] == f"hold52-{r['index']}-play")
        spans = selection_spans(events, rows, renderer, t, t+1500000)
        r['first_selections'] = spans
        r['plane'] = first_plane(rows, t, t+1000000)
        r['startup'] = startup(rows, t, t+1000000)
        for j in r['jumps']:
            hi = j['at_us']
            lo = hi-j['selected_gap_us']
            j['gap_cost_us'] = window_cost(rows, lo, hi)
            j['preceding_150ms_us'] = window_cost(rows, max(t, hi-150000), hi)
            if route is not None:
                j['flip_in_frame_in_gap'] = sum(1 for q in chain if q['pid'] == gpu
                    and q['model'] == 2 and q['in_frame'] is not None and lo <= q['in_frame'] < hi)
    return dict(playback=playback, producer=wp.summary(chain))


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__)
    for name in ('trace', 'page', 'driver'):
        ap.add_argument(name, type=Path)
    ap.add_argument('--route', type=Path)
    args = ap.parse_args()
    raw = json.loads(args.trace.read_bytes())
    events = es.extract(raw['traceEvents']) if isinstance(raw, dict) else raw
    route = wt.read_etw(args.route) if args.route else None
    print(json.dumps(analyze(events, json.loads(args.page.read_bytes()),
                             vt.events(args.driver.read_bytes()), route), indent=2))
