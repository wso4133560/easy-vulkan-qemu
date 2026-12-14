import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "tools"))
from edge_startup import inspect_play, evaluate


def example():
    return dict(ended=True, playMs=0, total=150, dropped=3,
                frames=[[200, 0], [240, .96], [321, 1.04], [480, 1.5]],
                mediaClock=[[201, 0, 201, 5, 1, 0], [241, .99, 241, 26, 2, .96],
                            [322, 1.06, 322, 30, 3, 1.04], [481, 1.6, 481, 44, 3, 1.5],
                            [6150, 6, 6150, 150, 3, None]])


class Startup(unittest.TestCase):
    def test_crossing_and_end(self):
        p = inspect_play(example())
        self.assertEqual((p["first_ms"], p["gap_ms"], p["by1"]), (200, 81, 2))

    def test_no_missing_samples(self):
        r = example()
        r["mediaClock"].pop(1)
        with self.assertRaises(ValueError):
            inspect_play(r)

    def test_quality_reset(self):
        r = example()
        r["mediaClock"][1][4] = 0
        with self.assertRaises(ValueError):
            inspect_play(r)

    def test_terminal_sample_before_last_callback(self):
        r = example()
        r["duration"] = 6
        r["frames"].append([6144, 5.96])
        r["mediaClock"].append([6152, 6, 6152, 150, 3, 5.96])
        self.assertEqual(inspect_play(r), inspect_play(example()))
        r["mediaClock"][-2][4] -= 1
        with self.assertRaises(ValueError):
            inspect_play(r)
        r["mediaClock"][-2][4] += 1
        r["mediaClock"][-2][1] = 5.7
        with self.assertRaises(ValueError):
            inspect_play(r)

    def test_limits_before_rounding(self):
        p = dict(total=150, dropped=1, by1=1, gap_ms=80)
        self.assertTrue(evaluate([p]*10)["cadence_pass"])
        self.assertFalse(evaluate([p]*9)["cadence_pass"])
        self.assertFalse(evaluate([p]*5+[dict(p, dropped=2)]*5)["cadence_pass"])
        self.assertFalse(evaluate([p]*9+[dict(p, gap_ms=80.001)])["cadence_pass"])


if __name__ == "__main__":
    unittest.main()
