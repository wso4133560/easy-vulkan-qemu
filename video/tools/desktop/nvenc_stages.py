#!/usr/bin/env python3
"""Validate one EVQ-Trace connection and summarize monotonic host timings."""
import argparse
import csv
import re
from pathlib import Path

FIELDS = ('seq slot ticket size depth reset generation pts end offer compose input '
          'begin queued wake ready start opened registered mapped submit locked '
          'copied unlocked unmapped done consume lock append first last ack').split()
STAGES = ('offer-compose input-begin begin-returned begin-queued queued-wake '
          'wake-ready ready-start start-opened regbegin-registered mapbegin-mapped '
          'mapped-submit submit-locked locked-copied copied-unlocked unlocked-unmapped '
          'start-unmapped done-consume consume-lock lock-append append-first '
          'append-last last-ack input-next input-append').split()


def decode(lines, summary):
    marker = re.findall(r'EVQ-Trace rows=(\d+) overflow=(\d+)', summary)
    counts = re.findall(r'EVQ-GL on=1 offered=\d+ frames=(\d+)', summary)
    if len(marker) != 1 or len(counts) != 1 or marker[0][1] != '0':
        raise ValueError('expected exactly one complete trace and GL summary')
    direct = re.findall(r'EVQ-Double handoffs=(\d+)', summary)
    if direct:
        copies = re.findall(r'EVQ-Async on=1 copies=(\d+)', summary)
        if (len(direct) != 1 or copies != ['0']
                or not int(counts[0]) <= int(direct[0]) <= int(counts[0]) + 1):
            raise ValueError('inconsistent double-buffer counters')
    if 'EVQ-Submit' in summary:
        triggers = re.findall(
            r'EVQ-Submit compose=(\d+) done=(\d+) ack=(\d+) force=(\d+) '
            r'writable=(\d+) poll=(\d+) bypass=\d+(?=\s|$)', summary)
        if (not direct or summary.count('EVQ-Submit') != 1 or len(triggers) != 1
                or sum(map(int, triggers[0])) != int(direct[0])):
            raise ValueError('inconsistent submit counters')
    if 'EVQ-Probe' in summary:
        probes = re.findall(r'EVQ-Probe samples=(\d+) delays=\d+ truncated=0(?=\s|$)', summary)
        offers = re.findall(r'EVQ-GL on=1 offered=(\d+)', summary)
        if summary.count('EVQ-Probe') != 1 or probes != offers:
            raise ValueError('incomplete input probe')
    records = []
    for line in lines:
        if not line.startswith('EVQ-T '):
            continue
        r = dict(zip(FIELDS, map(int, line.split()[1:]), strict=True))
        prev = records[-1] if records else None
        if r['depth'] not in (1, 2) or not r['ticket'] or r['size'] <= 0:
            raise ValueError('invalid credit, ticket or byte count')
        if prev:
            if (r['ticket'] <= prev['ticket'] or r['generation'] < prev['generation']
                    or r['end'] < prev['end'] + r['size']):
                raise ValueError('ticket, generation or byte order violation')
            prev['next'] = r['input']
        if not prev or prev['generation'] != r['generation']:
            if r['pts'] != 1 or r['reset'] != 2:
                raise ValueError('generation must start with a reset')
        elif r['pts'] != prev['pts'] + 1:
            raise ValueError('missing or reordered output')
        if direct:
            expected = 0
            if prev and prev['generation'] == r['generation']:
                # A forced repeat of a still frame stays on the same target.
                expected = prev['slot'] ^ int(prev['seq'] != r['seq'])
                if (r['seq'] < prev['seq'] or not prev['unmapped']
                        or r['begin'] < prev['unmapped']):
                    raise ValueError('unsafe double-buffer handoff order')
            if not r['queued'] or r['slot'] != expected:
                raise ValueError('unexpected double-buffer target')
        elif r['queued'] and r['slot'] != (r['pts'] - 1) % 3:
            raise ValueError('unexpected slot')
        r['mapbegin'] = r['registered'] or r['start']
        r['regbegin'] = r['opened'] or r['start']
        r['returned'] = r['queued'] or r['append']
        records.append(r)
    if len(records) != int(marker[0][0]) or len(records) != int(counts[0]):
        raise ValueError('event count differs from reported frames')
    return records


def summarize(records):
    import numpy as np
    for stage in STAGES:
        start, end = stage.split('-')
        values = [r[end] - r[start] for r in records if r.get(start) and r.get(end)]
        if not values:
            continue
        if min(values) < 0:
            raise ValueError(f'negative duration for {stage}')
        stats = np.percentile(values, [50, 95, 99, 100])
        yield dict(phase=stage, n=len(values), p50_ms=round(stats[0]/1000, 4),
                   p95_ms=round(stats[1]/1000, 4), p99_ms=round(stats[2]/1000, 4),
                   max_ms=stats[3]/1000, over16=sum(v > 16667 for v in values),
                   over33=sum(v > 33333 for v in values))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('trace', type=Path)
    parser.add_argument('summary', type=Path)
    parser.add_argument('out', type=Path)
    args = parser.parse_args()
    data = decode(args.trace.read_text().splitlines(), args.summary.read_text())
    if not data:
        parser.error('no successful GL encodes')
    rows = list(summarize(data))
    with args.out.open('x', newline='') as fp:
        writer = csv.DictWriter(fp, fieldnames=rows[0].keys())
        writer.writeheader()
        writer.writerows(rows)


if __name__ == '__main__':
    main()
