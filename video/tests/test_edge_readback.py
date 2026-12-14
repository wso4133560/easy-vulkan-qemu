import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / 'tools'))
import edge_readback as p


def stage(k, start, end, **kwargs):
    r = dict(pid=10, thread=20, view=7, session=28, seq=0, info=1280, aux=720,
             stage='stage-' + k, start=start, end=end, us=end-start)
    return {**r, **kwargs}


def example():
    return [stage('create', 101, 112), stage('copy', 113, 114),
            stage('map', 116, 150), stage('unmap', 160, 161)]


def mark():
    return dict(kind=2, width=1280, height=720, record=132000, submit=133000, ret=136000,
                top=137000, prev=139000, done=140000, period=1, cpu=0, gpu=0, error=50, serial=0)


class TestReadback(unittest.TestCase):
    def test_chain_and_partition(self):
        chain = p.match_stages(example() + [stage('copy', 114, 115, view=8)], 10, 20, 100, 170)
        result = p.partition(chain, [mark()], 0, 100)
        self.assertEqual(result['pre_record_us'], 16)
        self.assertEqual(result['submit_to_top_us'], 4)
        self.assertEqual(result['gpu_copy_us'], 1)
        self.assertEqual(result['post_gpu_us'], 10)
        self.assertEqual(result['mapped_interval_us'], 10)
        self.assertEqual(result['map_us'], 34)

    def test_incomplete_mismatched_or_retried(self):
        for broken in [example()[:-1], example() + [stage('map-failed', 114, 115)],
                       example() + [stage('map', 125, 142)], example()[::-1][1:]]:
            with self.assertRaises(ValueError):
                p.match_stages(broken, 10, 20, 100, 170)
        for field in ('pid', 'thread', 'view', 'info', 'session', 'seq'):
            data = example()
            data[2][field] += 1
            with self.assertRaises(ValueError):
                p.match_stages(data, 10, 20, 100, 170)

    def test_ambiguous_or_inverted_stamps(self):
        chain = p.match_stages(example(), 10, 20, 100, 170)
        for bad in [[], [mark(), mark()], [dict(mark(), width=960)],
                    [dict(mark(), done=151000)], [dict(mark(), top=121000)]]:
            with self.assertRaises(ValueError):
                p.partition(chain, bad, 0, 100)

    def test_clock_identity(self):
        def event(end, kind):
            return p.vt.EVENT.pack(end-1, end, kind, 2, 3, 0, 0, 8, 0, 0)
        data = p.vt.HEADER.pack(b'EVQAVT01', 3, 0) + event(41, 77) + event(35, 76) + event(46, 7)
        row = dict(bar=1, index=0, qpc_us=41, before_ns=500, after_ns=600)
        rows = [dict(row, bar=0), row, dict(row, index=1, qpc_us=35), dict(row, index=2, qpc_us=46)]
        self.assertEqual(list(p.anchors(data, 1, rows)), [(41, 500, 600), (46, 500, 600)])
        for invalid in [dict(row, qpc_us=42), dict(row, index=-1), dict(row, index=3), row]:
            with self.assertRaises(ValueError):
                list(p.anchors(data, 1, [row, invalid]))

    def test_overlap_and_bad_submission(self):
        with self.assertRaises(ValueError):
            p.match_stages(example()[:2] + [stage('map', 113, 150)] + example()[-1:], 10, 20, 100, 170)
        with self.assertRaises(ValueError):
            p.partition(example(), [dict(mark(), ret=132000)], 0, 100)

    def test_copy_already_recorded(self):
        chain = p.match_stages(example(), 10, 20, 100, 170)
        result = p.partition(chain, [dict(mark(), record=114000)], 0, 100)
        self.assertEqual(result['pre_record_us'], 0)
        self.assertEqual(result['record_to_submit_us'], 17)


if __name__ == '__main__':
    unittest.main()
