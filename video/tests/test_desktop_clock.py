"""Offline invariants for the private Windows desktop present clock."""
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
GL = ROOT / "patches/qemu_display/gl"


def module(path):
    spec = importlib.util.spec_from_file_location(path.stem, path)
    value = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(value)
    return value


clock = module(ROOT / "video/tools/desktop/present_clock.py")
build = module(GL / "build-scanout-umd.py")


class TestPresentClock(unittest.TestCase):
    def test_optional_stage(self):
        with tempfile.TemporaryDirectory() as directory:
            base = Path(directory)
            for before, (filename, after) in build.RECIPES.items():
                video = base / before
                vendor = video / "guest/triton"
                vendor.mkdir(parents=True)
                (vendor / "sources.json").write_text(json.dumps({"after": {build.DXGI: before}}))
                (vendor / filename).write_bytes(b"pinned")
                for active in (False, True):
                    dest, digest = build.stage(video, base / (after + str(active)), active)
                    self.assertEqual(digest, build.CLOCK_OUTPUT[after] if active else after)
                    self.assertEqual(json.loads((dest / "sources.json").read_text())["after"][build.DXGI], digest)
                    self.assertEqual((dest / "evq_present_clock.h").exists(), active)
                    patch = (dest / filename).read_bytes()
                    self.assertIn((GL / "scanout-gate.patch").read_bytes(), patch)
                    self.assertEqual((GL / "present-clock.patch").read_bytes() in patch, active)
                self.assertEqual((vendor / filename).read_bytes(), b"pinned")

    def test_continuous_clock(self):
        header = "hz,pid,tid,dwm,entry,gate,flushed,armed,complete,submit,returned,fence,result\n"
        first = "100,10,11,1,1,2,3,4,5,6,7,55,0\n"
        last = "100,10,11,1,10,11,12,13,14,15,16,56,0\n"
        with tempfile.TemporaryDirectory() as directory:
            csv = Path(directory) / "presents.csv"
            csv.write_text(header + last + first)
            self.assertEqual([x["fence"] for x in clock.load_events(csv)], [55, 56])
            for bad in ("101,10,", "100,12,"):
                csv.write_text(header + first + last.replace("100,10,", bad))
                with self.assertRaises(ValueError):
                    clock.load_events(csv)
            for old, new in [("56,0", "57,0"), (",1,10", ",0,10"),
                             ("13,14", "16,14"), ("56,0", "56,-1")]:
                csv.write_text(header + first + last.replace(old, new))
                with self.assertRaises(ValueError):
                    clock.load_events(csv)

    def test_markers(self):
        markers = "\n".join(f"200 {group} 10 100000 {i}" for group in "AB" for i in range(5))
        self.assertEqual(clock.markers(markers, 100000), [100] * 10)
        for fault in [markers[10:], markers.replace("A", "B"), markers + "\n0"]:
            with self.assertRaises(ValueError):
                clock.markers(fault, 100000)
        with self.assertRaises(ValueError):
            clock.markers(markers, 1000)

    def test_extremes(self):
        self.assertEqual(clock.largest_gap([1, 5, 62, 65]), (57, 5))
        self.assertEqual(clock.percentile([2, 8, 3, 1], 0.5), 2.5)


if __name__ == "__main__":
    unittest.main()
