"""Clock and attribution checks. No guest, GPU or capture required."""
import pathlib
import sys
import struct
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "tools"))
import venus_timeline as vt
import venus_capture as vc


def capture(rows, count=None):
    data = vt.HEADER.pack(b"EVQAVT01", len(rows) if count is None else count, 0)
    return data + b"".join(vt.EVENT.pack(*row) for row in rows)


class Timeline(unittest.TestCase):

    def test_arm_only_free_iv42_space_and_capture_exact_bytes(self):
        with tempfile.TemporaryDirectory() as folder:
            bar = pathlib.Path(folder) / "bar.mem"
            with bar.open("wb") as f:
                f.truncate(32 << 20)
            with self.assertRaises(ValueError):
                vc.arm(bar)
            with bar.open("r+b") as f:
                f.write(struct.pack("<8sII", b"EDGEIV42", 42, 32 << 20))
                for pos in (8191, 1 << 20):
                    f.seek(pos)
                    f.write(b"$")
            vc.arm(bar)
            with self.assertRaises(ValueError):
                vc.arm(bar)
            data = capture([(100, 103, 24, 77, 19, 22, 3, 45, 200, 9)])
            with bar.open("r+b") as f:
                f.seek(vt.OFFSET)
                f.write(data)
            out = bar.with_suffix(".avt")
            self.assertEqual(vc.collect(bar, out), 1)
            self.assertEqual(out.read_bytes(), data)
            self.assertEqual(vt.events(data)[0]["stage"], "texture-ready")
            with bar.open("rb") as f:
                f.seek(8191)
                self.assertEqual(f.read(9), b"$" + bytes(8))
                f.seek(1 << 20)
                self.assertEqual(f.read(1), b"$")
            vc.arm(bar)
            self.assertEqual(vc.collect(bar, bar.with_suffix(".empty")), 0)
            self.assertFalse(bar.with_suffix(".empty").exists())

    def test_same_resource_different_layer_and_last_write(self):
        # Populate two layers. Overwrite one of them before its first use.
        ev = vt.events(capture([
            (1, 6, 1, 7, 1, 8, 1, 3, 0, 12), (7, 8, 15, 7, 1, 8, 1, 3, 4, 0),
            (9, 12, 1, 7, 1, 8, 2, 3, 0, 8), (13, 15, 15, 7, 1, 8, 2, 3, 6, 0),
            (16, 19, 1, 7, 1, 8, 3, 3, 0, 7), (20, 21, 15, 7, 1, 8, 3, 3, 4, 0),
            (25, 27, 6, 7, 1, 0, 0, 3, 0, 5), (31, 36, 6, 7, 1, 0, 0, 3, 0, 7),
            (33, 38, 6, 42, 1, 0, 0, 3, 0, 7), (34, 35, 6, 7, 1, 0, 0, 0, 0, 7),
            (39, 40, 6, 7, 1, 0, 0, 3, 0, 0), (41, 42, 6, 7, 1, 0, 0, 3, 1, 5),
        ]))
        lineage = vt.consumers(ev)
        self.assertEqual([(v["seq"], v["layer"], v["end_to_vp_us"]) for v in lineage],
                         [(3, 4, 4), (2, 6, 16)])

    def test_incomplete_and_overflow_not_silently_counted(self):
        for data in (b"short", capture([], 1), capture([], vt.LIMIT + 1),
                     capture([(7, 6, 1, 1, 1, 1, 1, 1, 0, 0)]),
                     capture([(7, 8, 0, 1, 1, 1, 1, 1, 0, 0)])):
            with self.assertRaises(ValueError):
                vt.events(data)

    def test_shortest_clock_rtt_and_distinct_callback_gaps(self):
        row = {"frames": [[10, 0, 1], [61, .12, 2], [117, .24, 5], [156, .28, 6]],
               "anchors": [[0, 120000, 40], [8, 109000, 10], [300, 401000, 302]]}
        ev = vt.events(capture([(118000, 150000, 4, 77, 6, 2, 4, 3, 0, 0),
                                (163000, 198000, 4, 77, 6, 2, 5, 3, 0, 0)]))
        gaps = vt.align(row, ev)
        self.assertEqual(len(gaps), 1)
        self.assertEqual(gaps[0]["missed"], 2)
        self.assertEqual(gaps[0]["wall_us"], 51000)
        self.assertEqual(gaps[0]["end_us"], 161000)
        self.assertEqual(gaps[0]["anchor_half_rtt_us"], 1000)
        self.assertEqual(gaps[0]["overlap_us"], {"fence": 32000})

    def test_startup_window_and_thread_handoff(self):
        # The first-second boundary is exclusive. A present on another
        # device or process cannot supply the map's caller identity.
        rows = vt.events(capture([
            (99999,100005,36,7,4,0,0,3,1,0),
            (100000,100020,36,7,4,0,0,3,14,2),
            (101000,102000,16,7,4,0,0,0,0,0),
            (101010,101800,27,7,4,0,1,0,0,0),
            (101030,101790,27,8,4,0,1,0,0,0),
            (103000,104000,16,7,4,0,0,0,0,0),
            (103010,103800,27,7,5,0,2,0,0,0),
            (1100000,1101000,36,7,4,0,0,3,14,2),
        ]))
        run = dict(playMs=50, anchors=[[0,50000,0]])
        result = vt.startup(run, rows)
        self.assertEqual(result["plane_layers"], [14])
        self.assertEqual(result["plane_allocate_us"],20)
        self.assertEqual(result["map_threads"],dict(caller=1,worker=1,unknown=1))
        self.assertEqual(result["present"]["count"],2)

    def test_destination_overlap_requires_unique_map(self):
        rows = vt.events(capture([
            (40,150,16,7,4,0,0,0,0,0),
            (45,110,27,7,5,0,1,0,0,0),
            (51,130,29,7,4,2,1,0,960,540),
            (82,102,29,7,4,0,1,0,960,540),  # staging, not the destination
            (45,90,27,8,5,0,1,0,0,0),      # different process
            (151,300,16,7,4,0,0,0,0,0),
            (155,260,27,7,5,0,2,0,0,0),
            (164,225,29,7,4,2,2,0,992,704),
            (301,410,16,7,4,0,0,0,0,0),
            (305,390,27,7,5,0,3,0,0,0),
            (306,398,27,7,6,0,3,0,0,0),
            (310,335,29,7,4,2,3,0,32,32),
        ]))
        result = vt.startup(dict(playMs=0, anchors=[[0,1,0]]), rows)
        self.assertEqual(result["destination"], dict(
            count=3, total_us=165, matched=2, after_map_us=20,
            after_map_count=1, by_size={"960x540":1, "992x704":1, "32x32":1}))

    def test_submission_is_separate_from_map(self):
        rows = vt.events(capture([
            (2,10,39,7,4,0,0,0,960,540),
            (3,9,40,7,4,0,0,0,960,540),
            (20,100,16,7,4,0,0,0,0,0),
            (21,22,38,7,4,1,0,0,960,540),
            (23,36,37,7,4,0,5,0,960,540),
            (37,49,41,7,4,0,5,0,960,540),
            (38,70,42,7,6,0,5,0,960,540),
            (23,70,27,7,6,0,5,0,0,0),
        ]))
        result = vt.startup(dict(playMs=0,anchors=[[0,1,0]]),rows)
        self.assertEqual(result["blt-submit"]["max_us"],13)
        self.assertEqual(result["blt-wait"]["max_us"],32)
        self.assertEqual(result["blt-lock"]["max_us"],12)
        self.assertEqual(result["private_source"],1)
        self.assertEqual(result["backbuffer"]["max_us"],8)
        self.assertEqual(result["companion"]["max_us"],6)

    def test_count_valid_events_and_refuse_missing_clock(self):
        ev = vt.events(capture([(1, 8, 3, 7, 8, 4, 1, 1, 2, 1)]))
        self.assertEqual(ev[0]["stage"], "queue")
        self.assertEqual(ev[0]["us"], 7)
        with self.assertRaises(ValueError):
            vt.align({"frames": []}, ev)


    def test_view_preparation_is_separate_from_reader_preparation(self):
        rows = vt.events(capture([
            (16,70,36,7,4,0,0,10,14,0),
            (75,90,36,7,8,2,0,11,14,0),
            (1000010,1000011,36,7,4,2,0,12,14,0),
        ]))
        result = vt.startup(dict(playMs=0, anchors=[[0,1,0]]), rows)
        self.assertEqual(result["early_plane_arrays"], 0)
        self.assertEqual(result["view_plane_arrays"], 1)
        self.assertEqual(result["plane_allocate_us"], 69)

    def test_vp_prepare_phase_and_actual_cost(self):
        # The device call occurs before decoder trace activation. Its cost
        # lives in aux, not the interval used to report it at decoder open.
        rows = vt.events(capture([
            (10,11,48,7,4,22,1,0,0,190),
            (16,70,36,7,4,1,0,11,14,0),
            (21,22,48,8,5,24,2,0,0x80004002,4),
            (1000010,1000011,36,7,4,1,0,11,14,0),
        ]))
        result = vt.startup(dict(playMs=0, anchors=[[0,1,0]]), rows)
        self.assertEqual(result["pipeline_hints"], [
            dict(phase=1, status=0, cpu_us=190, session=22),
            dict(phase=2, status=0x80004002, cpu_us=4, session=24)])
        self.assertEqual(result["early_plane_arrays"], 1)
        self.assertEqual(result["plane_allocate_us"], 54)
        self.assertEqual(result["vp-warm"]["count"], 0)
        self.assertEqual(result["present"]["count"], 0)

    def test_warm_draw_is_not_a_displayed_frame(self):
        rows = vt.events(capture([
            (30,101,47,7,4,1,1,17,0,0),
            (200,420,6,7,4,0,1,17,0,1),
        ]))
        result = vt.startup(dict(playMs=0, anchors=[[0,1,0]]), rows)
        self.assertEqual(result["vp-warm"]["count"], 1)
        self.assertEqual(result["vp-warm"]["max_us"], 71)
        self.assertEqual(result["present"]["count"], 0)

    def test_transfer_matching_including_ambiguous_wait(self):
        rows = vt.events(capture([
            (2,50,16,7,4,0,0,0,0,0),
            (4,6,37,7,4,1,5,0,960,540),
            (8,43,42,7,5,0,5,0,960,540),
            (8,33,42,7,5,0,5,0,960,720),
            (7,31,42,7,5,0,5,1,960,540),
            (9,38,42,8,5,0,5,0,960,540),
            (52,120,16,7,4,0,0,0,0,0),
            (54,56,37,7,4,1,5,0,960,540),
            (58,83,42,7,5,0,5,0,960,540),
            (59,81,42,7,6,0,5,0,960,540),
        ]))
        result = vt.startup(dict(playMs=0, anchors=[[0,1,0]]), rows)["transfers"]
        self.assertEqual(result["unmatched"], 1)
        self.assertEqual(result["by_size"]["960x540"], [
            dict(start_us=4, submit_us=2, before_map_us=2, map_us=35,
                 present_us=48, explicit=True, worker=True)])

    def test_copy_completion_distinguishes_pending_retry_and_missing(self):
        def read(state, retry=False, duplicate=False):
            rows = [(1, 150, 16, 7, 8, 0, 0, 0, 0, 0),
                    (4, 15, 37, 7, 8, 0, 9, 23, 960, 540),
                    (8, 14, 53, 7, 8, int(state is not None), 9, 23, 960, 540),
                    (33, 97, 42, 7, 8, 0, 9, 23, 960, 540),
                    (16, 23, 54, 9, 8, 1, 9, 23, 960, 540)]
            if state is not None:
                rows.extend([(25, 30, 54, 7, 8, state, 9, 23, 960, 540)] * (1 + duplicate))
            if retry:
                rows.append((33, 44, 55, 7, 8, 0, 9, 23, 960, 540))
            return vt.startup(dict(playMs=0, anchors=[[0, 1, 0]]), vt.events(capture(rows)))["transfers"]
        for state, label in ((None, "unavailable"), (0, "pending"), (1, "complete"), (2, "removed")):
            r = read(state)["by_size"]["960x540"][0]
            self.assertEqual((r["fence"], r["signal_us"], r["retry"]), (label, 6, False))
        self.assertTrue(read(1, retry=True)["by_size"]["960x540"][0]["retry"])
        self.assertEqual(read(0, retry=True)["unmatched"], 1)
        self.assertEqual(read(1, duplicate=True)["unmatched"], 1)


    def test_window_cost_never_uses_size_alone(self):
        events = [
            (10, 120, 39, 1, 2, 0, 34, 0, 960, 540),
            (11,  31, 49, 1, 2, 1, 34, 1, 960, 540),
            (32,  40, 50, 1, 2, 1, 34, 0, 960, 540),
            (41,  93, 51, 1, 2, 1, 34, 0, 960, 540),
            (94, 101, 52, 1, 2, 1, 34, 0, 960, 540),
            (11, 119, 39, 2, 2, 0, 34, 0, 960, 540),
        ]
        def costs(raw):
            rows = vt.events(capture(raw))
            return vt.startup(dict(playMs=0, anchors=[[0, 1, 0]]), rows)["window_costs"]
        a, b = costs(events)
        self.assertTrue(a["matched"] and a["success"] and a["reused"])
        self.assertEqual(a["cost_us"]["window-allocate"], 52)
        self.assertEqual(a["other_us"], 23)
        self.assertFalse(b["matched"])
        self.assertFalse(costs(events + [events[1]])[0]["matched"])
        for changes in ({0: 24}, {9: 1}, {4: 3}, {6: 9}):
            bad = list(events[2])
            for index, value in changes.items():
                bad[index] = value
            self.assertFalse(costs(events[:2] + [bad] + events[3:])[0]["matched"])


    def test_handoff_is_bounded_and_does_not_double_count(self):
        rows = vt.events(capture([
            (100000, 100003, 6, 7, 4, 0, 0, 0, 0, 0),
            (40000, 80000, 39, 7, 4, 0, 0, 0, 960, 540),
            (60000, 70000, 40, 7, 4, 0, 0, 0, 960, 540),
            (75000, 85000, 16, 7, 4, 0, 1, 1, 0, 0),
            (76000, 84000, 42, 7, 5, 0, 1, 1, 960, 540),
            (90000, 160000, 16, 8, 4, 0, 0, 0, 0, 0),
            (90000, 160000, 16, 7, 5, 0, 0, 0, 0, 0),
            (175000, 210000, 16, 7, 4, 0, 0, 0, 0, 0),
        ]))
        result = vt.startup(dict(playMs=0, anchors=[[0, 1, 0]]), rows)["handoff"]
        self.assertEqual(result["covered_us"], 30000)
        self.assertEqual(result["present_us"], 15000)
        self.assertEqual(result["backbuffer_us"], 20000)
        self.assertIsNone(vt.handoff_cost([], rows, 0, 1000000))


    def test_switch_surface_distinguishes_wait_from_copy_and_clips(self):
        # Window [60000, 180000]. Worker may run on a different thread.
        raw = [(100000,100040,6,7,4,0,0,0,0,0),
               (50000,61000,39,7,4,0,1,0,32,32),
               (60000,61000,39,7,4,0,2,0,32,32),
               (59000,63000,39,7,5,0,3,0,32,32),
               (155000,182000,16,7,4,0,0,0,0,0),
               (155000,182000,16,8,4,0,0,0,0,0),
               (155100,155120,37,7,4,0,9,5,32,32),
               (155125,179900,42,7,8,0,9,5,32,32),
               (155125,179900,42,8,8,0,9,5,32,32),
               (179990,180002,28,7,8,0,9,5,0,4096)]
        def surface(extra):
            rows = vt.events(capture(raw + extra))
            return vt.startup(dict(playMs=0, anchors=[[0,1,0]]), rows)["handoff"]
        result = surface([])
        self.assertEqual(result["unmatched_surfaces"], 0)
        self.assertEqual(result["surfaces"]["32x32"], dict(
            backbuffer_us=1000, present_us=25000, covered_us=26000,
            wait_us=24775, copy_us=10, presents=1, workers=1))
        for bad in [raw[6], raw[7], raw[9], (155000,182000,16,7,4,0,0,0,0,0)]:
            outcome = surface([bad])
            self.assertGreater(outcome["unmatched_surfaces"], 0)
            self.assertEqual(outcome["surfaces"]["32x32"]["presents"], 0)

    def test_spare_work_is_not_a_foreground_creation(self):
        rows = vt.events(capture([
            (2,5,46,7,4,0,0,87,960,540),
            (1,70,39,7,4,0,0,0,960,540),
            (72,160,44,7,5,1,0,87,960,540),
            (81,82,46,7,4,1,0,87,960,540),
            (189,190,45,7,4,0,0,87,960,540),
            (188,212,39,7,4,0,0,0,960,540),
            (1000001,1000009,45,7,4,0,0,87,960,540),
        ]))
        result = vt.startup(dict(playMs=0, anchors=[[0,1,0]]), rows)
        self.assertEqual(result["spare-prepare"]["max_us"], 88)
        self.assertEqual(result["spare-hit"]["count"], 1)
        self.assertEqual(result["spare-miss"]["count"], 2)
        self.assertEqual(result["backbuffer"]["max_us"], 69)


if __name__ == "__main__":
    unittest.main()
