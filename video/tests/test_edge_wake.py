import sys
import unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from edge_wake import slices, totals, windows, analyze


class Wake(unittest.TestCase):
    def test_wait_and_dispatch(self):
        rows = [(10,'in',-1), (13,'out',5), (21,'ready',-1), (26,'in',-1), (29,'out',1), (35,'in',-1)]
        parts = list(slices(rows))
        self.assertEqual(totals(parts,12,32), dict(run=4, wait=8, ready=8, unknown=0,
                                                   longest_ready=5, longest_wait=8))
        # Only the intersection of each slice with the measured window counts.
        self.assertEqual(totals(parts,16,23)['wait'],5)
        self.assertEqual(totals(parts,16,23)['ready'],2)

    def test_missing_ready_is_unknown(self):
        parts = list(slices([(5,'out',5),(18,'in',-1),(20,'out',5)]))
        self.assertEqual(totals(parts,0,25)['unknown'],23)
        self.assertEqual(totals(parts,0,25)['wait'],0)
        with self.assertRaises(ValueError):
            list(slices([(7,'in',-1),(6,'out',5)]))

    def test_no_double_count_on_retry(self):
        parts = list(slices([(1,'out',5),(4,'ready',-1),(6,'ready',-1),(8,'in',-1)]))
        self.assertEqual(totals(parts,1,8)['ready'],4)

    def test_counter_and_long_gaps(self):
        run = dict(playMs=100, mediaClock=[[101,0,0,1,0],[130,.03,0,2,1],
                                         [235,.13,0,4,1],[270,.17,0,5,1]])
        self.assertEqual(list(windows(run,500000)),[(501000,530000,0,.03,1),(530000,635000,.03,.13,0)])

    def test_play_without_loss_still_reports_readback(self):
        trace = [dict(name='thread_name',pid=5,tid=k,ts=0,args=dict(name=name))
                 for k,name in enumerate(('CrGpuMain','VizCompositorThread','VideoFrameCompositor'),1)]
        trace += [dict(name='hold52-1-play',ts=100,pid=4,tid=4),
                  dict(name='SendBeginFrameDecision',pid=5,tid=2,ts=400),
                  dict(name='RasterImplementation::ReadbackImagePixels',pid=4,tid=4,ts=150,dur=5000)]
        run = dict(playMs=0,mediaClock=[[0,0,0,1,0],[40,.04,0,2,0]],dropped=0)
        sched = [dict(qpc_us=t,event=kind,state=5,tid=tid)
                 for tid in range(1,5) for t,kind in [(0,'in'),(50000,'out')]]
        out = analyze(trace,run,sched)
        self.assertEqual(out['intervals'],[])
        self.assertEqual(out['first_tasks']['RasterImplementation::ReadbackImagePixels'],
                         dict(count=1,max_us=5000))
        self.assertEqual(out['threads_us']['CrRendererMain']['run'],40000)
        with self.assertRaises(ValueError):
            analyze(trace,run,[])


if __name__ == '__main__':
    unittest.main()
