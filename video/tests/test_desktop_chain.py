"""Unit tests for the private composition clock. No graphics device needed."""
from pathlib import Path
import unittest
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools" / "desktop"))
import window_chain as chain


class ConsumptionTest(unittest.TestCase):
    def event(self, kind, t, key=123, pid=None, start=None):
        return dict(kind=kind, a=t if start is None else start, b=t, key=key, width=1024,
                    height=736, pid=pid or (11 if kind in (1, 3, 7, 8) else 12), seq=7)

    def test_reopen_uses_open_that_preceded_draw(self):
        e = self.event
        row, = chain.link([e(1, 1), e(2, 2), e(9, 3), e(5, 4),
                           e(2, 7, start=6), e(4, 8), e(5, 9)], {11}, 12)
        self.assertEqual((row['open_start'], row['open'], row['read']), (6, 7, 9))

    def test_cannot_disambiguate_overlapping_opens(self):
        with self.assertRaises(ValueError):
            chain.link([self.event(1, 1), self.event(2, 2), self.event(2, 3)], {11}, 12)

    def test_after_close_is_not_consumption(self):
        e = self.event
        row, = chain.link([e(1, 1), e(2, 2), e(9, 4), e(5, 5)], {11}, 12)
        self.assertEqual(row['open'], 2)
        self.assertIsNone(row['read'])

    def test_extent_disagreement_is_not_consumption(self):
        with self.assertRaises(ValueError):
            chain.link([self.event(1, 1), dict(self.event(2, 2), height=720)], {11}, 12)

    def test_same_size_not_same_resource(self):
        e = self.event
        rows = [e(1, 5), e(2, 9), e(3, 10), e(4, 12), e(5, 13, 345), e(5, 15)]
        result = chain.link(rows, {11}, 12)
        self.assertEqual(len(result), 1)
        self.assertEqual(result[0]['read'], 15)
        self.assertEqual(result[0]['open'], 9)
        self.assertEqual(result[0]['submit'], 10)

    def test_open_is_not_draw(self):
        e = self.event
        result = chain.link([e(1, 5), e(2, 8), e(3, 9), e(4, 10), e(5, 12, pid=14)], {11}, 12)
        self.assertIsNone(result[0]['read'])

    def test_ambiguous_identity_rejected(self):
        with self.assertRaises(ValueError):
            chain.link([self.event(1, 1), self.event(1, 2)], {11}, 12)

    def test_ignore_reads_before_open(self):
        e = self.event
        rows = [e(1, 5), e(5, 6), e(2, 7), e(6, 8)]
        self.assertEqual(chain.link(rows, {11}, 12)[0]['read'], 8)

    def test_other_blt_does_not_prove_same_submission(self):
        e = self.event
        result = chain.link([e(1, 5), e(7, 7), e(2, 8), e(6, 10)], {11}, 12)
        self.assertIsNone(result[0]['submit'])
        self.assertEqual(result[0]['read'], 10)

    def test_concurrent_draw_during_second_create(self):
        def image(w, h, a, b, read=None, delay=None):
            return dict(width=w,height=h,pid=1,tid=4,create=a,complete=b,
                        submit=None,open=None,read=read,hold_start=delay,
                        hold_stop=None if delay is None else delay+32)
        rows = [image(1024,736,1,6),image(960,540,10,11,47),image(1024,736,33,70,delay=34)]
        r = chain.order(rows,"second",[0,52,85])
        self.assertEqual((r["video_read_in_hold"],r["primary_in_hold"]), (1,1))
        self.assertEqual(r["primary_after_video_read"], 51)
        with self.assertRaises(ValueError):
            chain.order(rows,"first",[0,52,85])
