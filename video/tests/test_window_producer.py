"""Fail closed on missing, misordered or stale producer evidence."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
from window_producer import collect, join, summary
from test_window_timing import capture


def trace(route=1):
    def e(kind, a, b, info, aux, tid=4):
        return dict(kind=kind, pid=10, thread=tid, seq=1, session=2, view=1,
                    start=a, end=b, info=info, aux=aux)

    records = [e(124, 2, 3, 320, 180), e(131, 2, 4, 0, 320 | (180 << 16)),
               e(132, 2, 5, 0, 0), e(125, 11, 14, route, 0),
               e(128, 10, 32, int(route == 1), 1)]
    if route == 1:
        records.extend([e(126, 15, 47, 5, 1, 5), e(127, 48, 50, 1, 0, 5)])
    else:
        records.append(e(126, 12, 13, 0, 1))
    return records


class Producer(unittest.TestCase):
    def test_flip(self):
        rows = join(collect(trace()), capture()[1])
        row = rows[0]
        self.assertEqual((row['info'], row['in_frame'], row['update']), (54, 60, 61))
        self.assertEqual(summary(rows)['2']['dxgi_before_observed'], 1)

    def test_composition_never_guesses_surface(self):
        row = join(collect(trace()), capture(7)[1])[0]
        for key in ('dxgi_stop', 'in_frame', 'update', 'confirmed'):
            self.assertIsNone(row[key])

    def test_synchronous_and_already_ready(self):
        for route in (0, 2):
            row = join(collect(trace(route)), capture()[1])[0]
            self.assertIsNone(row['notify'])
            self.assertLess(row['complete'], row['returned'])

    def test_flush_notification_is_bound_to_the_live_slot(self):
        records = trace(0)
        notice = dict(records[-1], kind=133, info=1)
        self.assertTrue(collect(records+[notice])[0]['flush_event'])
        self.assertFalse(collect(records)[0]['flush_event'])
        for change in [dict(thread=7), dict(start=11), dict(end=14), dict(info=0),
                       dict(aux=0), dict(seq=2), dict(view=2), dict(session=5)]:
            with self.assertRaises(ValueError):
                collect(records+[dict(notice, **change)])
        with self.assertRaises(ValueError):
            collect(records+[notice, notice])
        with self.assertRaises(ValueError):
            collect(trace(2)+[notice])
        with self.assertRaises(ValueError):
            collect(trace(1)+[notice])

    def test_no_partial_coverage_without_rectangles(self):
        events = trace()
        events[1]['info'] = 1
        with self.assertRaises(ValueError):
            collect(events)
        events[2]['info'] = 1
        self.assertEqual(collect(events)[0]['left'], 1)

    def test_conflicting_generations(self):
        for generation, shift in [(1, 60), (2, 20), (3, 60), (2, 60)]:
            extra = [dict(e, seq=2, view=generation, start=e['start']+shift,
                          end=e['end']+shift) for e in trace()]
            if generation == 2 and shift == 60:
                self.assertEqual(len(collect(trace()+extra)), 2)
            else:
                with self.assertRaises(ValueError):
                    collect(trace()+extra)

    def test_no_early_history_or_update(self):
        for kind in ('history-info', 'update', 'state'):
            etw = capture()[1]
            next(e for e in etw if e['kind'] == kind)['us'] = 47
            with self.assertRaises(ValueError):
                join(collect(trace()), etw)

    def test_failure_cases(self):
        for kind, field, value in [(124,'thread',8), (125,'aux',1), (126,'aux',0),
                                   (127,'start',46), (127,'aux',7), (128,'aux',0),
                                   (128,'end',12), (131,'aux',0), (132,'thread',7)]:
            events = trace()
            next(e for e in events if e['kind'] == kind)[field] = value
            with self.subTest(kind=kind, field=field), self.assertRaises(ValueError):
                collect(events)
        for events in ([], trace()[:-1], trace()*2):
            with self.assertRaises(ValueError):
                collect(events)

    def test_account_for_every_readback(self):
        events = trace()
        events.extend(dict(events[0], kind=k, info=1) for k in (130, 38, 27, 28, 41, 42))
        self.assertEqual(len(collect(events)), 1)
        events[-6]['info'] = 4
        with self.assertRaises(ValueError):
            collect(events)
        with self.assertRaises(ValueError):
            collect(events[:-6] + events[-5:])


if __name__ == '__main__':
    unittest.main()
