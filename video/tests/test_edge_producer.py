"""Synthetic failures and timing boundaries for the real producer trace."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from edge_producer import first_plane, selection_spans, startup, window_cost
from edge_selection import SELECT


def event(stage, start, end, **kw):
    return dict(dict(stage=stage, pid=2, thread=3, view=1, session=0,
                     start=start, end=end, info=640, aux=480), **kw)


class ProducerStartup(unittest.TestCase):
    def test_worker_ready_and_interleaved_reader(self):
        trace = [event('plane-view', 12, 14),
                 event('plane-allocate', 14, 21, session=2, thread=9),
                 event('plane-allocate', 15, 30, view=2),
                 event('plane-allocate', 14, 25, pid=7),
                 event('plane-bind', 35, 36)]
        plane = first_plane(trace, 10, 40)
        self.assertEqual((plane['allocation'], plane['lead_us'], plane['view_to_bind_us']),
                         ('view', 14, 23))
        self.assertTrue(plane['other_thread'])
        self.assertIsNone(first_plane(trace, 40, 50))

    def test_cancel_falls_back_to_lazy_creation(self):
        rows = [event('plane-view', 10, 14), event('plane-bind', 30, 50),
                event('plane-allocate', 31, 49)]
        plane = first_plane(rows, 0, 60)
        self.assertEqual((plane['allocation'], plane['lead_us']), ('lazy', -19))
        self.assertEqual(first_plane(rows[:2], 0, 60)['allocation'], 'unobserved')

    def test_reject_ambiguous_or_invalid_preparation(self):
        a = event('plane-allocate', 21, 30, session=2, thread=9)
        rows = [event('plane-view', 20, 23), event('plane-bind', 25, 40)]
        for extra in ([a, a], [dict(a, thread=3)], [dict(a, start=19)],
                      [dict(a, end=41)], [dict(a, session=8)]):
            with self.assertRaises(ValueError):
                first_plane(rows + extra, 0, 50)

    def test_costs_are_clipped_unions(self):
        rows = [event('blt-source', 1, 22), event('blt-wait', 11, 21),
                event('backbuffer', 20, 52), event('window-image', 22, 48),
                event('plane-allocate', 8, 50, thread=9)]
        costs = window_cost(rows, 10, 47)
        self.assertEqual(costs['foreground_union'], 37)
        self.assertEqual(costs['blt-wait'], 10)
        self.assertEqual(costs['window-image'], 25)
        with self.assertRaises(ValueError):
            window_cost(rows, 20, 20)

    def test_spare_requires_unique_matching_outer_call(self):
        frame = event('backbuffer', 10, 30)
        hit = event('spare-hit', 12, 14)
        self.assertEqual(startup([frame, hit], 0, 100)['hits'], 1)
        for extra in ([frame, frame], [dict(frame, thread=9)], [dict(frame, aux=600)], []):
            with self.assertRaises(ValueError):
                startup(extra + [hit], 0, 100)

    def test_capture_previous_interval_without_crossing_threads_or_runs(self):
        selected = [dict(pid=7, tid=9, name=SELECT, ts=t, pts=p)
                    for t, p in ((2, 200000), (91, 240000), (133, 360000))]
        rows = [event('backbuffer', 10, 75)]
        item, = selection_spans(selected, rows, 7, 1, 134)
        self.assertEqual(item['steps_us'], [89, 42])
        self.assertEqual(item['cost_us']['foreground_union'], 65)
        self.assertFalse(selection_spans(selected, rows, 7, 3, 134))
        selected[0]['tid'] = 4
        self.assertFalse(selection_spans(selected, rows, 7, 1, 134))


if __name__ == '__main__':
    unittest.main()
