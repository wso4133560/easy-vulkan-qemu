"""Check generation, producer, and publication ordering in one WDDM AVT capture."""
import argparse
from collections import defaultdict
import json
from pathlib import Path

import venus_timeline as vt


def analyze(events):
    phases = ('slot-submit', 'slot-written', 'slot-wait', 'slot-published')
    blits = ('blt-source', 'blt-submit', 'blt-lock', 'blt-wait', 'blt-copy')
    slots = defaultdict(dict)
    copies = defaultdict(list)
    for event in events:
        name = event['stage']
        if name in ('error', 'slot-fallback', 'blt-fallback'):
            raise ValueError('driver failure or fallback')
        if name not in phases + blits:
            continue
        key = event['pid'], event['seq']
        if name in blits:
            copies[key].append(event)
            continue
        ticket = key + (event['session'], event['info'], event['view'])
        if name in slots[ticket]:
            raise ValueError('duplicate receipt')
        slots[ticket][name] = event
    if not slots:
        raise ValueError('no window tickets')
    streams = {}
    used = set()
    out = []
    for key, group in sorted(slots.items(), key=lambda t: min(x['start'] for x in t[1].values())):
        pid, seq, owner, index, generation = key
        if not owner or index >= 3 or set(group) != set(phases):
            raise ValueError('missing or invalid ticket')
        start, write, wait, end = (group[k] for k in phases)
        if start['aux'] != 1 or write['aux'] not in (1,2) or wait['aux'] != 1 or end['aux'] != 1:
            raise ValueError('GPU signal, receipt or unlock failed')
        main = start['thread']
        worker = write['thread']
        if main == worker or wait['thread'] != main or end['thread'] != main:
            raise ValueError('ownership mismatch')
        old_index, prev, released = streams.get((pid,owner), (index,0,0))
        if index != old_index or generation != prev+1 or start['start'] < released:
            raise ValueError('reused or stale generation')
        streams[pid,owner] = index, generation, end['end']
        def one(stage, tid):
            hits = [x for x in copies[pid,seq] if x['stage'] == stage and x['thread'] == tid
                    and x['start'] <= end['end'] and x['end'] >= start['start']]
            if len(hits) != 1 or id(hits[0]) in used:
                raise ValueError('ambiguous or absent '+stage)
            used.add(id(hits[0]))
            return hits[0]
        source, submit, lock, mapped, copied = (one(name, main if i<3 else worker)
                                               for i,name in enumerate(blits))
        w,h = submit['info'],submit['aux']
        if (not lock['session'] or not w or not h or copied['aux'] != w*h*4
                or any((x['info'],x['aux']) != (w,h) for x in (mapped,lock,source))
                or any(x['view'] != submit['view'] for x in (lock,source,mapped,copied))):
            raise ValueError('invalid allocation, shape or view')
        if not (source['start'] <= submit['start'] <= start['start'] <= start['end'] <= submit['end']
                <= write['start'] <= mapped['start'] <= mapped['end'] <= copied['start']
                and submit['end'] <= lock['start'] <= lock['end'] <= wait['start'] <= copied['start']
                and copied['end'] <= write['end'] <= wait['end'] <= end['start']
                and end['end'] <= source['end']):
            raise ValueError('out-of-order handoff')
        # Partition only the caller's critical interval. A worker can enter
        # Map before Lock returns, or even before the caller starts waiting.
        cuts = [wait['start'], max(wait['start'], mapped['start']),
                max(wait['start'], mapped['end']), copied['start'], copied['end'],
                write['end'], wait['end']]
        parts = [b-a for a, b in zip(cuts, cuts[1:])]
        if min(parts) < 0 or sum(parts) != wait['us']:
            raise ValueError('invalid wait partition')
        out.append(dict(pid=pid, seq=seq, stream=owner, slot=index, generation=generation,
                        width=w, height=h, producer=worker, consumer=main,
                        fence_ready=write['aux']==2, map_us=mapped['us'], copy_us=copied['us'],
                        wait_us=wait['us'], wait_before_map_us=parts[0],
                        wait_map_us=parts[1], wait_before_copy_us=parts[2],
                        wait_copy_us=parts[3], wait_after_copy_us=parts[4],
                        wait_resume_us=parts[5], publication_us=end['end']-start['start']))
    if len(used) != sum(map(len,copies.values())):
        raise ValueError('unaccounted copy')
    return out


if __name__ == '__main__':
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument('trace', type=Path)
    args = cli.parse_args()
    print(json.dumps(analyze(vt.events(args.trace.read_bytes())), allow_nan=False))
