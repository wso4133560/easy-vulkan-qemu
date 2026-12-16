"""Clipped, non-additive stage accounting."""
from pathlib import Path
import sys
import unittest
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'/'desktop'))
import handoff_stages as s


class StageTest(unittest.TestCase):
    def test_clipped_union(self):
        self.assertAlmostEqual(s.cover([(-1,1),(0,3),(4,6)],0,5),4)

    def test_other_thread_cannot_own_registration(self):
        stage=dict(stage="backbuffer",info=32,aux=32,pid=4,tid=6,seq=1,a=4,b=7)
        row=s.split([stage,dict(stage,tid=8)],4,6,2,10)
        self.assertEqual(row['small_count'],1)
        self.assertEqual(row['small_register'],3)

    def test_same_job_and_process_wait(self):
        src=dict(stage="blt-source",info=32,aux=32,pid=4,tid=6,seq=1,a=4,b=9)
        wait=dict(src,stage="blt-wait",tid=7,a=5,b=8)
        row=s.split([src,wait,dict(wait,pid=8),dict(wait,seq=2)],4,6,3,7)
        self.assertEqual(row['small_source'],3)
        self.assertEqual(row['map_span'],2)
        self.assertEqual(row['covered'],3)
        self.assertEqual(row['uncovered'],1)

    def test_ambiguous_workers_rejected(self):
        src=dict(stage="blt-source",info=32,aux=32,pid=4,tid=6,seq=1,a=4,b=9)
        wait=dict(src,stage="blt-wait",tid=7,a=5,b=8)
        with self.assertRaises(ValueError):
            s.split([src,wait,dict(wait,tid=8)],4,6,3,7)
