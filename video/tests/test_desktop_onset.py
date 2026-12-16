"""Guest-clock and frame identity invariants for the private startup experiment."""
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools/desktop"))
try:
    import onset_clock as oc
finally:
    sys.path.pop(0)


def callback(pts, count, now):
    return ([now, pts/60, count], [now, 0, now, count, 1, pts/60, now-1, now+1, .005])


class TestDesktopOnset(unittest.TestCase):
    def test_clocks(self):
        self.assertEqual(oc.page_offset([(1, 12000, 3), (5, 16000, 7)]), (10000, 1101))
        for bad in [[], [(5, 6, 4)], [(1, 12000, 2), (5, 30000, 6)]]:
            with self.assertRaises(ValueError):
                oc.page_offset(bad)

    def test_callback_skip_is_not_a_drop(self):
        frames, readings = zip(callback(8, 7, 180), callback(10, 9, 224), callback(11, 10, 233))
        run = dict(frames=frames, mediaClock=list(readings)+[[0]*5+[None]*4], playMs=100)
        _, info = oc.video(run)
        self.assertEqual((info["video_ms"], info["skipped_callbacks"], info["drop_change"]),
                         (44, 1, 0))
        run["frames"] = frames[:-1]
        with self.assertRaises(ValueError):
            oc.video(run)

    def test_only_launched_tree(self):
        serial = ("EVQ_EDGE_CHILD 999 6 1\nEVQ_EDGE_CHILD 999 7 6\nEVQ_EDGE_CHILD 999 8 7\n"
                  "EVQ_EDGE_CHILD 999 12 4\nEdge pid=6 tag=venus-short-77 other\n")
        self.assertEqual(oc.edge_processes(serial, "77"), {6, 7, 8})
        for bad in (serial.replace("999 7", "888 7"), serial.replace("pid=6", "pid=4")):
            with self.assertRaises(ValueError):
                oc.edge_processes(bad, "77")
        events = [dict(qpc=1500, provider="dxgi", pid=p) for p in (7, 12, 4)]
        times = oc.window(events, {6, 7, 8}, 4, 10000, 100000)
        self.assertEqual([(x["pid"], x["ms"]) for x in times], [(7, 50)])

    def test_no_time_only_id_or_double_count(self):
        sizes = [(1024, 736), (960, 540), (960, 540), (32, 32)]
        steps = [dict(stage="backbuffer", info=w, aux=h, a=4*i, b=4*i+3, duration=3,
                      tid=10, pid=1) for i, (w, h) in enumerate(sizes)]
        steps.append(dict(stage="window-image", duration=2, a=1, b=3))
        result = oc.creation(steps, [], 0)
        self.assertEqual((result["first"], result["last"], result["create_ms"]), (0, 15, 12))
        self.assertIsNone(result["ddi_end_ms"])
        steps[1]["tid"] = 11
        self.assertEqual(oc.creation(steps, [], 0)["burst"], 0)

    def test_call_duration_and_outside_are_disjoint(self):
        seq = [dict(source="edge", ms=t, pid=3, tid=4, id=i)
               for t, i in ((3, 42), (5, 43), (40, 42))]
        r = oc.edge_call(seq, 3, 40)
        self.assertEqual((r["call_ms"], r["inter_call_ms"]), (2, 35))
        with self.assertRaises(ValueError):
            oc.edge_call(seq[::2], 3, 40)
        seq[1]["tid"] = 8
        with self.assertRaises(ValueError):
            oc.edge_call(seq, 3, 40)

    def test_gap_crosses_boundaries(self):
        self.assertEqual(oc.stat_interval("x", [0, 150], 60, 90)["x_ms"], 150)

    def test_independent_window(self):
        page = [dict(presentation=20, pts=0)]
        events = [dict(source="edge", pid=3, tid=4, ms=t, id=i) for t, i in
                  [(100, 42), (102, 43), (151, 42), (152, 43), (200, 42)]]
        events += [dict(source="dwm", ms=t, id=15) for t in (111, 130, 164, 190, 201)]
        events += [dict(source="dwm", ms=t, id=196) for t in (113, 173, 192)]
        presents = [dict(entry=t, armed=t+1, complete=t+2, returned=t+3)
                    for t in (115, 175, 195)]
        result = oc.nominal(page, events, presents, [dict(ms=t) for t in (119, 183, 202)])
        self.assertEqual((result["driver_ms"], result["outside_ms"]), (3, 57))
        self.assertEqual((result["early_schedules"], result["first_update_ms"]), (2, 58))

    def test_crossings(self):
        self.assertTrue(oc.focus(5, 11))
        self.assertFalse(oc.focus(11, 13))
        self.assertEqual(oc.stat_interval("x", [1, 60, 73, 86, 140], 68, 82)["x_ms"], 13)
        with self.assertRaises(ValueError):
            oc.stat_interval("x", [0, 54], 68, 82)


if __name__ == "__main__":
    unittest.main()
