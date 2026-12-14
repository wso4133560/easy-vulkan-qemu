"""Unit tests for the bounded, build-only DXBC input pair."""
from pathlib import Path
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "guest/dxvk"))
import video_profile as profile
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
from venus_library import snapshot


def container(vertex):
    # Test layout only. Actual hash and instruction validation belong to DXVK.
    return b"DXBC" + bytes(16) + struct.pack("<6I", 1, 80, 3, 44, 52, 60) + (
        b"ISGN" + bytes(4) + b"OSGN" + bytes(4) + b"SHDR" +
        struct.pack("<4I", 12, int(vertex) << 16 | 0x40, 3, 0))


class ProfileTest(unittest.TestCase):
    def test_requires_two_distinct_stages(self):
        with tempfile.TemporaryDirectory() as tmp:
            vs, ps, output = [Path(tmp) / name for name in ("vs", "ps", "out")]
            vs.write_bytes(container(True))
            ps.write_bytes(container(False))
            with self.assertRaises(ValueError):
                profile.generate(ps, vs, output)
            self.assertFalse(output.exists())
            profile.generate(vs, ps, output)
            self.assertIn("profileCount = 2;", output.read_text())

    def test_rejects_incomplete_or_ambiguous_inputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "candidate"
            original = container(True)
            for index, val in [(0, 0), (24, 2000), (28, 33), (32, 52), (36, 63),
                               (40, 0xffffffff), (52, 1), (64, 64), (72, 4)]:
                data = bytearray(original)
                struct.pack_into("<I", data, index, val)
                path.write_bytes(data)
                with self.subTest(index=index), self.assertRaises(ValueError):
                    profile.read_stage(path, True)
            for data in [bytes(8193), original[:-1], b""]:
                path.write_bytes(data)
                with self.assertRaises(ValueError):
                    profile.read_stage(path, True)


class ThreadScopeTest(unittest.TestCase):
    def test_hits_are_scoped_to_the_copy_and_submission(self):
        def row(stage, start, end, tid=7, seq=8):
            return dict(kind=60, pid=5, view=22, seq=seq, stage=stage,
                        thread=tid, start=start, end=end)
        wait = row("blt-wait", 110, 170, 9)
        copy = row("cs-copy", 150, 151)
        data = [copy, row("cs-ready-vs", 130, 130), row("cs-ready-fs", 135, 136),
                row("cs-ready-vs", 120, 125, 3), row("cs-ready-vs", 95, 96),
                row("cs-ready-fs", 130, 132, seq=3), row("cs-ready-fs", 160, 161),
                row("cs-library-lock", 102, 120), row("cs-library-lock", 115, 122),
                row("map-sync-cs", 101, 152, 9), row("map-wait-gpu", 155, 185, 9)]
        result = snapshot(data, 100, wait)
        self.assertEqual((result["vs"], result["fs"]), (1, 1))
        self.assertEqual((result["lock_us"], result["command_us"], result["resource_us"]),
                         (12, 42, 15))
        for invalid in ([], data + [copy], [copy] + [data[1]] * 63):
            with self.assertRaises(ValueError):
                snapshot(invalid, 100, wait)


if __name__ == "__main__":
    unittest.main()
