"""Audit Edge's startup selection, buffering, compositor submission and quality.
The browser trace and the media clock are separate domains. Never equate an
attempted SubmitFrame, a sink submission, a page callback and a physical scan.
"""
import argparse
import json
import re
from pathlib import Path

from edge_selection import DECODE, DROP, RENDER, SELECT, UPDATE

START = 'RendererImpl::StartPlayback'
PAUSE = 'RendererImpl::PausePlayback'
STATE = 'RendererImpl::OnBufferingStateChange'
SUBMIT = 'VideoFrameSubmitter::SubmitFrame'
SINK = 'VideoFrameSinkBundle::SubmitCompositorFrame'
NAMES = {DECODE, DROP, RENDER, SELECT, UPDATE, START, PAUSE, STATE, SUBMIT, SINK}
MARK = re.compile(r'hold52-[12]-(play|ended|first-rvfc)$')
PTS = re.compile(r'\btimestamp:\s*(-?\d+)')


def extract(raw):
    """Whitelist marker names, numbers and known video buffering states only."""
    rows = []
    for e in raw:
        name = e.get('name', '')
        if name not in NAMES and not MARK.fullmatch(name):
            continue
        args = e.get('args', {})
        r = dict(name=name, ts=int(e['ts']), us=int(e.get('dur', 0)),
                 pid=int(e['pid']), tid=int(e['tid']))
        if r['us'] < 0:
            raise ValueError('negative event duration')
        if name == STATE:
            if args.get('type') != 'video':
                continue
            state = args.get('state')
            if state == 'BUFFERING_HAVE_NOTHING (DECODER_UNDERFLOW)':
                r['state'] = 'underflow'
            elif state == 'BUFFERING_HAVE_ENOUGH':
                r['state'] = 'ready'
            else:
                r['state'] = 'other'
        if name in (SELECT, DECODE, SUBMIT, RENDER):
            stamp = PTS.search(str(args.get('frame', '')))
            r['pts'] = int(stamp[1]) if stamp else None
        if name == UPDATE:
            for key in ('deadline_min', 'deadline_max'):
                if type(args.get(key)) is int:
                    r[key] = args[key]
        if name == DROP:
            if type(args.get('count')) is not int or args['count'] <= 0:
                raise ValueError('invalid dropped-frame count')
            r['count'] = args['count']
        rows.append(r)
    return sorted(rows, key=lambda e: e['ts'])


def nested(a, b):
    return (a['pid'] == b['pid'] and a['tid'] == b['tid'] and
            a['ts'] <= b['ts'] and b['ts'] + b['us'] <= a['ts'] + a['us'])


def measure(events, run):
    """Analyze one isolated 25 fps play. Missing observations stay unknown."""
    def marker(which):
        hits = [e for e in events if e['name'] == f"hold52-{run['index']}-{which}"]
        if len(hits) != 1:
            raise ValueError('missing or ambiguous playback marker')
        return hits[0]

    begin, end = marker('play'), marker('ended')
    t = begin['ts']
    if (not run['ended'] or begin['pid'] != end['pid'] or end['ts'] <= t or
            not run['frames'] or not run['mediaClock']):
        raise ValueError('incomplete playback')
    active = sorted((e for e in events if e['pid'] == begin['pid'] and
                     t <= e['ts'] < end['ts']), key=lambda e: e['ts'])
    early = [e for e in active if e['ts'] - t < 500000]
    notices = [e for e in active if e['name'] == DROP]
    ticks = run['mediaClock']
    if (ticks[-1][4] != run['dropped'] or not 0 <= run['dropped'] <= run['total']
            or any(a[4] > b[4] or a[0] > b[0] for a, b in zip(ticks, ticks[1:]))):
        raise ValueError('inconsistent page counter')

    def first(name, **values):
        return next((e for e in early if e['name'] == name and
                     all(e.get(k) == v for k, v in values.items())), None)

    def at(e):
        return e['ts'] - t if e else None

    def pts(e):
        return e.get('pts') if e else None

    def delta(a, b):
        return a['ts'] - b['ts'] if a and b else None

    def ordered(*rows):
        return all(rows) and all(a['ts'] <= b['ts'] for a, b in zip(rows, rows[1:]))

    zero, second = first(DECODE, pts=0), first(DECODE, pts=40000)
    select, attempt = first(SELECT), first(SUBMIT)
    updates = [e for e in early if e['name'] == UPDATE and select and
               e['tid'] == select['tid'] and e['ts'] >= select['ts']]
    renders = [e for e in early if e['name'] == RENDER]
    update = next((e for e in updates if any(nested(e, r) for r in renders)), None)
    render = next((e for e in renders if update and nested(update, e)), None)
    sent = parent = None
    for sink in (e for e in early if e['name'] == SINK):
        matches = [e for e in early if e['name'] == SUBMIT and nested(e, sink)]
        if len(matches) > 1:
            raise ValueError('ambiguous video submission')
        if matches:
            sent, parent = sink, matches[0]
            break
    enough = first(STATE, state='ready')
    under = first(STATE, state='underflow')
    pause = first(PAUSE)
    resume = next((e for e in early if e['name'] == START and pause and e['ts'] > pause['ts']), None)
    notice = first(DROP)
    shown = next((q for q in ticks if q[4] > 0), None)
    counted = sum(e['count'] for e in notices)
    inside = bool(second and notice and nested(second, notice))
    signature = (ordered(zero, select, attempt, update, under, pause, second, notice, resume)
                 and ordered(enough, under) and pts(select) == pts(attempt) == pts(render) == 0
                 and notice['count'] == 1 and inside)
    return dict(index=run['index'], pid=begin['pid'], start_us=t, page_drops=run['dropped'],
                notices=counted, count_matches=counted == run['dropped'],
                decode0_us=at(zero), decode40_us=at(second), decode_gap_us=delta(second, zero),
                ready_us=at(enough), start_playback_us=at(first(START)),
                select_us=at(select), select_pts=pts(select), attempt_us=at(attempt),
                attempt_pts=pts(attempt), first_update_us=at(update), first_render_pts=pts(render),
                first_update_min_us=update['deadline_min']-t if update and 'deadline_min' in update else None,
                decode_lead_us=delta(update, second), underflow_us=at(under), pause_us=at(pause),
                notice_us=at(notice), notice_count=notice['count'] if notice else None,
                notice_in_second_decode=inside, ordered_underflow=signature,
                resume_us=at(resume), pause_duration_us=delta(resume, pause),
                selected40_us=at(first(SELECT, pts=40000)), sink_us=at(sent),
                sink_pts=pts(parent), sink_observed=sent is not None,
                sink_after_notice=ordered(notice, sent) if sent and notice else None,
                first_rvfc_us=at(first(f"hold52-{run['index']}-first-rvfc")),
                quality_sample_us=round((shown[0]-run['playMs'])*1000) if shown else None,
                quality_media_us=round(shown[1]*1000000) if shown else None,
                quality_pts=round(shown[5]*1000000) if shown and shown[5] is not None else None,
                by40ms=sum(q[4] - (ticks[i-1][4] if i else 0)
                           for i, q in enumerate(ticks) if q[1] <= .040))


def analyze(events, page):
    runs = page['runs']
    if [r['index'] for r in runs] != [1, 2] or page.get('error'):
        raise ValueError('expected two complete plays')
    rows = [measure(events, r) for r in runs]
    if rows[0]['start_us'] >= rows[1]['start_us'] or any(
            e['name'] == 'hold52-1-ended' and e['ts'] >= rows[1]['start_us'] for e in events):
        raise ValueError('overlapping playback markers')
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('trace', type=Path)
    ap.add_argument('page', type=Path)
    ap.add_argument('--numeric', type=Path)
    args = ap.parse_args()
    data = json.loads(args.trace.read_bytes())
    events = extract(data['traceEvents']) if isinstance(data, dict) else data
    result = analyze(events, json.loads(args.page.read_bytes()))
    if args.numeric:
        if not isinstance(data, dict):
            ap.error('--numeric requires the original trace')
        args.numeric.write_text(json.dumps(events, separators=(',', ':'))+'\n', encoding='utf8')
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
