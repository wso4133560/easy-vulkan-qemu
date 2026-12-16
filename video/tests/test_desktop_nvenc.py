"""RFB NVENC timing log integrity checks."""
import unittest
from desktop.nvenc_stages import FIELDS, decode, summarize


def item(pts, **extra):
    fields = dict.fromkeys(FIELDS, 0)
    fields.update(seq=pts, pts=pts, generation=1, ticket=pts+1, slot=(pts-1)%3,
                  depth=2, reset=2 if pts == 1 else 0, size=200, end=pts*200,
                  begin=9000, queued=9020, wake=9042, submit=9700, locked=11000)
    fields.update(extra)
    return 'EVQ-T ' + ' '.join(str(fields[k]) for k in FIELDS)


SUMMARY = 'EVQ-Trace rows=2 overflow=0\nEVQ-GL on=1 offered=4 frames=2'


class EncoderTest(unittest.TestCase):
    def test_timing(self):
        data = decode([item(1), item(2)], SUMMARY)
        phases = {x['phase']: x for x in summarize(data)}
        self.assertEqual(phases['submit-locked']['p95_ms'], 1.3)
        self.assertEqual(phases['begin-returned']['p50_ms'], 0.02)
        self.assertNotIn('last-ack', phases)

    def test_incomplete(self):
        for lines, summary in [([item(1)], SUMMARY),
                               ([item(1), item(2)], SUMMARY.replace('overflow=0','overflow=1'))]:
            with self.assertRaises(ValueError):
                decode(lines, summary)

    def test_order(self):
        for bad in (item(3), item(2, slot=0), item(2, depth=3), item(2, ticket=2),
                    item(2, end=350), item(1, ticket=4, generation=2, end=400, reset=0)):
            with self.assertRaises(ValueError):
                decode([item(1), bad], SUMMARY)

    def test_direct(self):
        summary = SUMMARY + '\nEVQ-Double handoffs=2\nEVQ-Async on=1 copies=0'
        first = item(1, unmapped=11001)
        for seq, slot in ((2, 1), (4, 1), (1, 0)):
            rows = [first, item(2, begin=12000, seq=seq, slot=slot)]
            self.assertEqual(len(decode(rows, summary)), 2)

    def test_direct_guard(self):
        summary = SUMMARY + '\nEVQ-Double handoffs=2\nEVQ-Async on=1 copies=0'
        first = item(1, unmapped=11001)
        for bad in (item(2), item(2, begin=12000, slot=0),
                    item(2, begin=12000, seq=1), item(2, begin=12000, slot=2)):
            with self.assertRaises(ValueError):
                decode([first, bad], summary)
        for bad in ('copies=1', 'handoffs=1'):
            name = bad.split('=')[0]
            log = summary.replace(name + ('=0' if name == 'copies' else '=2'), bad)
            with self.assertRaises(ValueError):
                decode([first, item(2, begin=12000)], log)

    def test_submit(self):
        rows = [item(1, unmapped=11001), item(2, begin=12000)]
        base = SUMMARY + '\nEVQ-Double handoffs=2\nEVQ-Async on=1 copies=0'
        line = '\nEVQ-Submit compose=1 done=0 ack=1 force=0 writable=0 poll=0 bypass=325'
        self.assertEqual(len(decode(rows, base + line)), 2)
        for bad in (SUMMARY + line, base + line + line, base + line.replace('ack=1', 'ack=0'),
                    base + line.replace('writable=0 ', ''), base + line.replace('poll=0', 'poll=1')):
            with self.assertRaises(ValueError):
                decode(rows, bad)

    def test_probe(self):
        rows = [item(1), item(2)]
        probe = '\nEVQ-Probe samples=4 delays=7 truncated=0'
        self.assertEqual(len(decode(rows, SUMMARY + probe)), 2)
        for bad in (probe + probe, probe.replace('truncated=0', 'truncated=1'),
                    probe.replace('samples=4', 'samples=3')):
            with self.assertRaises(ValueError):
                decode(rows, SUMMARY + bad)

    def test_negative(self):
        with self.assertRaises(ValueError):
            list(summarize(decode([item(1), item(2, locked=300)], SUMMARY)))
