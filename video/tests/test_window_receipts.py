from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from window_receipts import analyze


def frame(seq=1, generation=1, index=0, owner=8, offset=0):
    def item(stage, a, b, worker=False, status=1):
        event = dict(stage=stage, start=a+offset, end=b+offset, us=b-a, pid=10,
                     thread=2 if worker else 1, seq=seq)
        if stage.startswith('slot-'):
            return dict(event, session=owner, view=generation, info=index, aux=status)
        return dict(event, session=1, view=9, info=960, aux=960*540*4 if stage=='blt-copy' else 540)
    return [
        item('blt-source', 1, 102),
        item('blt-submit', 3, 8),
        item('slot-submit', 4, 7),
        item('slot-written', 11, 80, True),
        item('blt-wait', 12, 60, True),
        item('blt-lock', 15, 30),
        item('slot-wait', 32, 85),
        item('blt-copy', 65, 77, True),
        item('slot-published', 92, 93),
    ]


class TestReceipts(unittest.TestCase):
    def test_interleaved_generations(self):
        records = frame() + frame(2, 1, 1, 17, 110) + frame(3, 2, 0, 8, 220)
        self.assertEqual([x['stream'] for x in analyze(records[::-1])], [8,17,8])

    def test_wait_intersection(self):
        for start, end, expected in [(12,60,[0,28,5,12,3,5]),
                                     (12,28,[0,0,33,12,3,5]),
                                     (38,60,[6,22,5,12,3,5])]:
            records = frame()
            records[4].update(start=start, end=end, us=end-start)
            row = analyze(records)[0]
            keys = ('before_map','map','before_copy','copy','after_copy','resume')
            self.assertEqual([row['wait_'+k+'_us'] for k in keys], expected)
            self.assertEqual(sum(expected), row['wait_us'])

    def test_missing_duplicate(self):
        for i in range(9):
            original = frame()
            with self.assertRaises(ValueError):
                analyze(original[:i] + original[i+1:])
            with self.assertRaises(ValueError):
                analyze(original + [original[i]])

    def test_failed_or_stale(self):
        for i, field, value in [
                (2,'aux',0), (3,'aux',0), (6,'aux',0), (8,'aux',0), (8,'view',2),
                (3,'session',11), (5,'session',0), (3,'thread',1), (6,'thread',2),
                (4,'pid',9), (7,'aux',128), (5,'info',1024), (7,'view',11),
                (6,'start',66), (8,'start',81), (7,'start',59), (4,'end',92)]:
            records = frame()
            records[i][field] = value
            with self.subTest(i=i, field=field), self.assertRaises(ValueError):
                analyze(records)

    def test_reuse(self):
        for gen, slot, offset in [(1,0,110),(3,0,110),(2,1,110),(2,0,70)]:
            with self.assertRaises(ValueError):
                analyze(frame()+frame(2,gen,slot,8,offset))

    def test_fallback(self):
        for stage in ('slot-fallback','blt-fallback','error'):
            with self.assertRaises(ValueError):
                analyze(frame()+[dict(stage=stage)])


if __name__ == '__main__':
    unittest.main()
