"""Reject ambiguous or stale pool leases even when every API reports success."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import window_route
from window_pool import analyze
from venus_timeline import STAGES


def sample():
    rows = []
    for n, owner in ((1, 11), (2, 12), (3, 12)):
        def add(kind, a, b, info=0, aux=1):
            rows.append(dict(stage=STAGES[kind], kind=kind, start=100*n+a,
                             end=100*n+b, us=b-a, thread=4, pid=10, session=5,
                             seq=n, view=n, info=info, aux=aux))
        add(100, 1, 2, owner, (0, 2, 1)[n-1])
        add(97, 1, 3, 128, 64)
        add(115, 0, 10)
        add(38, 0, 11, 128, 64)
        add(92, 16, 28)
        add(113, 29, 30)
        for code, start in [(101, 12), (105, 24), (109, 104)]:
            if n==3 and code==109:
                continue
            for i in range(4):
                add(code+i, start, start+1, 0, 0)
    return rows


class WindowPoolTest(unittest.TestCase):
    def test_cross_and_same(self):
        result = analyze(sample())
        self.assertEqual([result[k] for k in ('cold', 'same', 'cross', 'relocks')], [1, 1, 1, 2])
        self.assertEqual(result['private_receipts'], 0)
        self.assertEqual(result['at_relock']['matched'], 0)

    def test_route_must_match_process_thread_and_interval(self):
        def blit(t, tid=4, pid=10, kind='blit'):
            return dict(tid=tid, pid=pid, us=t, kind=kind, value=1)
        log = [blit(117), blit(217, tid=5), blit(217, pid=11), blit(216-1),
               blit(225), blit(317), blit(318, kind='cancel')]
        r = window_route.analyze(sample(), log)
        self.assertEqual(r['classes'], {'redirected':1, 'unresolved':1, 'cancel':1})
        self.assertEqual(r['callbacks'], 3)

    def test_history_classification_does_not_invent_a_hardware_flip(self):
        log = [dict(tid=4, pid=10, us=119, kind='history-detail', value=2),
               dict(tid=4, pid=10, us=120, kind='present', value=-1)]
        r = window_route.analyze(sample(), log)
        self.assertEqual(r['classes'], {'history-redirected-flip':1, 'unresolved':2})
        self.assertNotIn('flip', r['in_brackets'])

    def test_invalid_sequences(self):
        for code, key, value in [(100,'info',11), (100,'aux',0), (113,'aux',0),
                                 (113,'end',400), (97,'info',64), (115,'end',229),
                                 (115,'info',1), (92,'thread',8), (107,'start',208),
                                 (109,'thread',5), (109,'end',360), (112,'view',8)]:
            with self.subTest(code=code, key=key):
                rows = sample()
                next(e for e in rows if e['view']==2 and e['kind']==code)[key] = value
                with self.assertRaises(ValueError):
                    analyze(rows)

    def test_gaps_and_duplicates(self):
        for kind in (100, 104, 109, 113, 115):
            rows = sample()
            e = next(r for r in rows if r['kind']==kind)
            with self.assertRaises(ValueError):
                analyze(rows+[e])
            rows.remove(e)
            with self.assertRaises(ValueError):
                analyze(rows)


if __name__ == '__main__':
    unittest.main()
