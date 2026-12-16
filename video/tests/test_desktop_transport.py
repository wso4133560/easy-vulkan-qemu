"""Keep RFB byte timing evidence independent from the frame count."""
import sys
import json
from tempfile import TemporaryDirectory
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]/"tools"/"desktop"))
import rfb_timing as transport


class ByteTiming(unittest.TestCase):
    def test_split_and_merged_messages(self):
        src = [(1, 10), (8, 90), (13, 50)]
        dst = [(4, 3), (9, 72), (25, 75)]
        self.assertEqual(transport.match(src, dst, 0),
                         [(1, 4, 3, 3), (8, 9, 1, 72), (13, 25, 12, 75)])

    def test_exact_byte_boundary_and_same_timestamp(self):
        self.assertEqual(transport.match([(1, 20), (2, 5)], [(7, 20), (7, 5)], 0),
                         [(1, 7, 6, 20), (2, 7, 5, 5)])

    def test_bad_streams(self):
        for tx, rx in (([], []), ([(1, 5)], [(2, 6)]), ([(1, 5)], [(2, 4)]),
                       ([(1, 0)], [(2, 0)]), ([(2, 2), (1, 1)], [(3, 3)]),
                       ([(1, 3)], [(4, 1), (3, 2)]), ([(5, 2)], [(2, 2)])):
            with self.subTest(src=tx, dst=rx):
                with self.assertRaises(ValueError):
                    transport.match(tx, rx, 1)

    def test_clock_uncertainty_does_not_fake_a_stall(self):
        pairs = transport.match([(9, 5), (40, 5), (42, 4)], [(7, 5), (100040, 5), (100047, 4)], 5)
        x = transport.summarize(pairs, 5)
        self.assertEqual(x["within_uncertainty"], 1)
        self.assertEqual(x["over_100ms"], 0)
        self.assertEqual(x["chunks"], 3)
        self.assertEqual(x["bytes"], 14)
        self.assertEqual(x["peak_lower_bound_ms"], 100)
        self.assertEqual(transport.summarize(pairs, 4)["over_100ms"], 1)

    def test_independent_clock_rate(self):
        # A 100 ppm drift changes the relative clock by 12 ms in two minutes.
        obs = []
        for j in range(120):
            sent = j * 1_000_000 + 7_000_000
            recv = sent + 1_000 + (300_000 if j % 9 == 0 else 0)
            obs.append((sent, 120_000_000 + j * 999_900 + 500, recv, recv-sent))
        fit = transport.clock_rate(obs, 120_001_000, 236_000_000)
        self.assertAlmostEqual(fit["rate_ppm"], -100, places=3)
        self.assertLessEqual(fit["peak_residual_us"], 1)
        self.assertEqual(transport.adjust(220_000_000, 120_000_000, fit), 219_990_000)
        for sampled in (obs[:20], obs[1:5], obs[::-1], obs + [obs[0]]):
            with self.assertRaises(ValueError):
                transport.clock_rate(sampled, 120_001_000, 236_000_000)
        with self.assertRaises(ValueError):
            transport.clock_rate(obs, 120_001_000, 280_000_000)

    def test_report_stops_on_missing_metadata(self):
        with TemporaryDirectory() as temp:
            root = Path(temp)
            d = root / 'client'
            d.mkdir()
            (d/'ready').write_text('connected {"rtt_ms": 4}')
            (d/'request.csv').write_text('120,10\n')
            (d/'wire.csv').write_text('start_us,end_us,bytes\n150,160,256\n')
            packet = dict(sent=[[110, 10]], received=[[150150, 256]],
                          busy=[], longTasks=False, shown=2, batched=True)
            (d/'received.json').write_text(json.dumps(packet))
            (root/'content.json').write_text(json.dumps(dict(canvas=[
                dict(start=125, end=200000, unique=2, unknown=0)])))
            (root/'canvas.csv').write_text('seq,frame\n1,0\n2,1\n')
            result = transport.analyze(root)
            self.assertEqual(result['plays'][0]['down']['over_100ms'], 1)
            self.assertIsNone(result['plays'][0]['client_long_tasks'])
            (root/'canvas.csv').write_text('seq,frame\n1,0\n')
            with self.assertRaisesRegex(ValueError, 'missing samples'):
                transport.analyze(root)
            (d/'wire.csv').write_text('start_us,end_us,bytes\n')
            with self.assertRaisesRegex(ValueError, 'empty byte stream'):
                transport.analyze(root)

    def test_echo_must_be_ordered_at_both_ends(self):
        q = [(j*500_000, j*500_000, j*500_000+2000, 2000) for j in range(101)]
        # One backward server sample cannot be concealed by a robust median.
        q[7] = (q[7][0], q[1][1], *q[7][2:])
        with self.assertRaisesRegex(ValueError, 'echo sequence'):
            transport.clock_rate(q, 12345, 49_000_000)

    def test_interval_includes_early_arrival_window(self):
        p = [(1, 8, 7, 1), (2, 15, 13, 5), (20, 25, 5, 8)]
        self.assertEqual(transport.window(p, 8, 20), [p[1]])
        self.assertEqual(transport.window(p, 7, 12), p[:2])
        with self.assertRaises(ValueError):
            transport.window(p, 4, 4)


if __name__ == "__main__":
    unittest.main()
