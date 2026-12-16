"""Check the readback dependency across an actual enclosing Present."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools" / "desktop"))
import readback_join as join


def records():
    def event(stage, a, b, tid=3, info=32, aux=32):
        return dict(pid=2, tid=tid, seq=1, stage=stage, a=a, b=b,
                    info=info, aux=aux, session=1)
    return [event("present", 1, 10, info=1), event("producer-fallback", 2, 2, info=1, aux=2),
            event("blt-source", 3, 9), event("blt-wait", 4, 8, tid=4),
            event("blt-lock", 5, 6), event("blt-copy", 8, 8.1, tid=4, aux=4096)]


class JoinTest(unittest.TestCase):
    def test_only_the_map_tail_is_exposed(self):
        data = records()
        r = join.link(data, data[2])
        self.assertEqual(r["map_after_lock"], 2)
        self.assertEqual(r["map_to_return"], 1)
        self.assertEqual(r["simple"], 0)
        self.assertEqual(r["shared"], 1)
        self.assertEqual(r["other_thread"], 1)

    def test_no_overlap_if_destination_ready_later(self):
        data = records()
        data[3]["b"] = 5
        self.assertEqual(join.link(data, data[2])["map_after_lock"], 0)

    def test_other_threads_and_jobs_excluded(self):
        data = records()
        for i, key in [(0,"tid"),(1,"pid"),(3,"seq"),(4,"tid"),(5,"tid")]:
            rows = list(data)
            rows[i] = dict(rows[i], **{key: 9})
            self.assertIsNone(join.link(rows, data[2]))

    def test_missing_or_ambiguous_data_stays_unknown(self):
        data = records()
        for i in (0, 1, 3, 4, 5):
            self.assertIsNone(join.link(data + [data[i]], data[2]))
        data[4]["session"] = 0
        self.assertIsNone(join.link(data, data[2]))
