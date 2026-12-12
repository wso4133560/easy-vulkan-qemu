"""Functional tests for the offline presentation audit, standard library only."""
import io
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from presentation_audit import analyze, load


class Audit(unittest.TestCase):
    def inspect(self, events):
        return analyze(load(io.StringIO("stream,kind,us,pts_us,duration_us\n" + events)))

    def test_variable_rate_and_repeated_display(self):
        # Decode order differs from PTS order. A second selection of the same
        # frame must not create a new media frame or reset the interval.
        totals, windows = self.inspect("""a,decode,3,2000,
a,decode,1,-10,
a,decode,2,1250,
a,decode,4,5000,
a,select,10,-10,
a,select,12,-10,
a,submit,13,-10,
a,submit,14,-10,
a,select,9000,5000,
a,pending,1,,1300
a,pending,2000,,8000
""")
        self.assertEqual(len(windows), 1)
        self.assertEqual(totals[0]["decoded"], 4)
        self.assertEqual(totals[0]["selected"], 2)
        self.assertEqual(totals[0]["selected_without_submit"], 1)
        self.assertEqual(totals[0]["unselected"], 2)
        self.assertEqual(windows[0]["frame_budget_us"], 1260)
        self.assertEqual(windows[0]["ready_before_previous"], 2)
        self.assertEqual(windows[0]["longest_overlap_us"], 7000)
        self.assertEqual(windows[0]["full_budget_pending"], 1)

    def test_boundaries_and_multiple_streams(self):
        totals, windows = self.inspect("""a,decode,1,0,
a,decode,1,10,
a,decode,50,20,
a,decode,2,30,
a,decode,99,40,
a,select,3,10,
a,select,45,30,
a,pending,0,,3
a,pending,45,,400
b,decode,0,0,
b,select,2,0,
b,submit,10,0,
""")
        self.assertEqual(len(totals), 2)
        self.assertEqual(totals[0]["unselected"], 3)
        self.assertEqual(totals[0]["outside"], 2)
        self.assertEqual(totals[1]["unselected"], 0)
        self.assertEqual(windows[0]["ready_by_next"], 0)
        self.assertEqual(windows[0]["longest_overlap_us"], 0)

    def test_adjacent_waits_are_not_one_stall(self):
        _, windows = self.inspect("""a,decode,0,0,
a,decode,1,12,
a,select,2,0,
a,select,29,12,
a,pending,0,,10
a,pending,10,,11
""")
        self.assertEqual(windows[0]["longest_overlap_us"], 11)
        self.assertEqual(windows[0]["full_budget_pending"], 0)

    def test_stage_union_with_pending(self):
        from presentation_audit import add_stages
        streams = load(io.StringIO("""stream,kind,us,pts_us,duration_us
x,decode,0,10,
x,select,5,10,
x,decode,0,20,
x,select,25,20,
x,decode,0,50,
x,select,40,50,
x,pending,7,,6
x,pending,10,,8
x,pending,22,,8
y,decode,0,9,
y,select,2,9,
y,decode,0,16,
y,select,7,16,
"""))
        _, windows = analyze(streams)
        columns = add_stages(streams, windows, io.StringIO("""stream,stage,us,duration_us
x,copy,21,10
y,copy,-2,6
x,draw,14,5
x,copy,7,6
x,copy,2,11
x,copy,12,4
x,draw,40,3
"""))
        self.assertEqual(columns, ["stage_copy_us", "pending_copy_us", "stage_draw_us", "pending_draw_us"])
        self.assertEqual([[w[k] for k in columns] for w in windows],
                         [[15, 12, 5, 4], [6, 5, 0, 0], [2, "", "", ""]])
        # Merging jobs for coverage must not change the single-swap metric.
        self.assertEqual(windows[0]["longest_overlap_us"], 8)
        self.assertEqual(windows[0]["full_budget_pending"], 0)

    def test_invalid_stage_events(self):
        from presentation_audit import add_stages
        streams = load(io.StringIO("stream,kind,us,pts_us,duration_us\na,decode,1,0,\n"))
        for invalid in ("", "a,foo,2,0", "a,foo,2,-1", "a,,3,5", "a,b,3", "a,foo,3,5,6",
                        "a,=formula,0,1", "unknown,draw,0,1"):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                add_stages(streams, [], io.StringIO("stream,stage,us,duration_us\n" + invalid))

    def test_incomplete_or_ambiguous_input(self):
        for cases in [
            "", "a,decode,0,0,\na,select,0,2,\n",
            "a,decode,1,4,\na,decode,3,4,\n",
            "a,decode,1,4,\na,submit,3,4,\n",
            "a,decode,1,4,\na,select,0,4,\n",
            "a,decode,1,4,\na,select,7,4,\na,submit,4,4,\n",
            "a,decode,0,0,\na,decode,1,4,\na,select,2,4,\na,select,3,0,\n",
            "a,pending,3,,0\n", "a,other,1,3,\n", ",decode,1,2,\n",
        ]:
            with self.subTest(cases=cases), self.assertRaises(ValueError):
                self.inspect(cases)


if __name__ == "__main__":
    unittest.main()
