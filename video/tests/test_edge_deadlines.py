"""Check swap identity, deadline matching, and the 25 Hz media-clock model."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import edge_deadlines as ed
import edge_selection as es


def event(kind, ts, tid=4, pid=7, us=5, **kw):
    return dict(kind=kind, ts=ts, tid=tid, pid=pid, us=us, **kw)


def chain():
    return [event('send', 10, display='100'), event('post', 15, 5, display='100'),
            event('tick', 20), event('frame', 21, frame=20, interval=10),
            event('full', 23, pending=1, limit=1), event('tick', 25),
            event('finish', 39, 5, display='100'), event('ack', 40, display='100'),
            event('frame', 41, frame=30, interval=10)]


class VizDeadlines(unittest.TestCase):
    def test_single_pending_and_resumption(self):
        rows, sent, bad = ed.swap_chains(chain(), 7, [])
        self.assertEqual(bad, 0)
        c, = rows
        self.assertEqual((c['ack_us'], c['ticks'], c['no_begin']), (30, 2, 1))
        self.assertTrue(c['single_pending'])
        self.assertEqual(sent[41], [c])
        self.assertEqual(c['to_post_us'] + c['post_to_finish_us'] +
                         c['finish_to_ack_us'], c['ack_us'])

    def test_no_nearest_neighbour_or_duplicate_match(self):
        for diff in [dict(tid=6), dict(pid=9), dict(display='99'), dict(ts=12)]:
            seq = chain()
            seq[-2].update(diff)
            self.assertEqual(ed.swap_chains(seq, 7, [])[0], [])
        self.assertEqual(ed.swap_chains(chain()+[chain()[0]], 7, [])[0], [])

    def test_resumption_needs_containment(self):
        for diff in [dict(tid=5), dict(pid=9), dict(ts=45)]:
            seq = chain()
            seq[-1].update(diff)
            self.assertIsNone(ed.swap_chains(seq, 7, [])[0][0]['resumed_at'])

    def test_same_timestamp_across_threads_is_ambiguous(self):
        ret = ed.swap_chains(chain()+[event('frame', 41, tid=10, frame=32, interval=10)], 7, [])
        self.assertIsNone(ret[0][0]['resumed_at'])

    def test_main_thread_cost_is_a_union(self):
        rows = [dict(stage=k, pid=7, thread=tid, start=x, end=y) for k,tid,x,y in [
            ('backbuffer', 5, 0, 22), ('producer-wait', 5, 18, 30),
            ('blt-source', 6, 30, 70), ('blt-wait', 9, 36, 42)]]
        costs = ed.swap_chains(chain(), 7, rows)[0][0]['cost_us']
        self.assertEqual(costs['foreground_union'], 20)
        self.assertEqual(costs['map_any_thread'], 4)

    def test_deadline_join(self):
        seq = [event('video', 43, pid=8, name=es.BEGIN, us=8),
               event('update', 44, pid=8, name=es.UPDATE, lo=40, hi=80),
               event('select', 45, pid=8, name=es.SELECT, pts=20)]
        d, = ed.decisions(seq, chain(), 7, 8)
        self.assertEqual((d['dispatch_us'], d['frame_at']), (2, 41))
        for extra in [chain()[-1], event('frame', 35, frame=31, interval=9)]:
            self.assertIsNone(ed.decisions(seq, chain()+[extra], 7, 8)[0]['frame_at'])
        seq[0]['tid'] = 5
        self.assertIsNone(ed.decisions(seq, chain(), 7, 8)[0]['frame_at'])

    def test_projection_is_bracketed(self):
        r = dict(mediaClock=[[300, .3, 300], [380, .38, 380]], duration=6, playMs=0)
        v = ed.estimate(r, 0, 344000, 240000, 40000)
        self.assertEqual(v['overlap_us'], [0, 16000, 24000, 0])
        self.assertEqual(v['excess_us'], 4000)
        self.assertIsNone(ed.estimate(r, 0, 402000, 240000, 40000))
        r['mediaClock'][1][1] = .3
        self.assertIsNone(ed.estimate(r, 0, 344000, 240000, 40000))

    def test_lifetime_and_numeric_filter(self):
        frame = event("src", 34, name='Graphics.Pipeline', args={
            "chrome_graphics_pipeline": {"step": "STEP_SWAP_BUFFERS_ACK",
                                         "display_trace_id": 2**58+1}, "title": "discard"})
        out = ed.extract([frame, event("other", 36, name='SendBeginFrameDecision')])
        self.assertEqual(out['viz'][0]['display'], str(2**58+1))
        self.assertNotIn("discard", repr(out))
        d = [dict(tid=1, pts=0), dict(tid=2, pts=40000)]
        ed.annotate(d, {}, 0)
        self.assertNotIn('estimate', d[1])


if __name__ == '__main__':
    unittest.main()
