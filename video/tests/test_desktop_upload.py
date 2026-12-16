"""Checks for the private, opt-in VirtIO 2D upload surface."""
import hashlib
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


PATCHES = Path(__file__).resolve().parents[2] / "patches" / "qemu_display"
GL = PATCHES / "gl"


class TestDesktopUpload(unittest.TestCase):
    def test_missing_gl_does_not_create_overlay(self):
        with tempfile.TemporaryDirectory() as root:
            out = Path(root) / "overlay"
            proc = subprocess.run(
                [sys.executable, str(PATCHES / "prepare.py"), root, str(out), "--upload"],
                capture_output=True, text=True, check=False,
            )
            self.assertEqual(2, proc.returncode)
            self.assertIn("--upload requires --gl-texture", proc.stderr)
            self.assertFalse(out.exists())

    def test_upload_recipe_pins_headers(self):
        spec = importlib.util.spec_from_file_location("desktop_prepare", PATCHES / "prepare.py")
        prepare = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(prepare)
        self.assertNotIn("virtio-gpu-virgl.c", prepare.GL_OUTPUT)
        self.assertIn("virtio-gpu-virgl.c", prepare.UPLOAD_OUTPUT)
        for f in ("evq_upload.h", "evq_upload_gl.h"):
            self.assertEqual(prepare.UPLOAD_OUTPUT[f], hashlib.sha256((GL / f).read_bytes()).hexdigest())
        for f in ("evq_nvenc.c", "evq_flow.h"):
            self.assertNotIn(f, prepare.UPLOAD_OUTPUT)

    @unittest.skipUnless(os.name == "posix" and shutil.which("cc"), "requires POSIX iovecs and cc")
    def test_incremental_input_and_reuse_under_pressure(self):
        with tempfile.TemporaryDirectory() as root:
            test = Path(root) / "transfer"
            subprocess.run(
                ["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                 str(GL / "upload-test.c"), "-o", str(test)], check=True,
            )
            result = subprocess.check_output([str(test)], text=True)
            self.assertIn("PASS staged IOV", result)

    @unittest.skipUnless(os.environ.get("EVQ_TEST_QEMU_11_1_4"), "set EVQ_TEST_QEMU_11_1_4 for overlay integration")
    def test_paired_overlay(self):
        with tempfile.TemporaryDirectory() as root:
            common = [sys.executable, str(PATCHES / "prepare.py"), os.environ["EVQ_TEST_QEMU_11_1_4"]]
            for name, extra in (("db", []), ("up", ["--upload"])):
                out = Path(root) / name
                subprocess.run(common + [str(out), "--h264", "--flow", "--gl-texture"] + extra,
                               stdout=subprocess.PIPE, check=True)
            db, up = Path(root) / "db", Path(root) / "up"
            self.assertFalse((db / "virtio-gpu-virgl.c").exists())
            self.assertTrue((up / "virtio-gpu-virgl.c").is_file())
            if os.name == "posix" and shutil.which("cc"):
                subprocess.run([sys.executable, str(GL / "verify_2d.py"), str(up)],
                               stdout=subprocess.PIPE, check=True)
            for f in ("evq_nvenc.c", "evq_flow.h", "vnc-jobs.c"):
                self.assertEqual((db / f).read_bytes(), (up / f).read_bytes())
            before = (db / "evq_async.inc").read_text()
            after = (up / "evq_async.inc").read_text()
            # Only the main-loop retirement record and cancellation branch differ.
            for a, b in (("static void evq_send(", "static void evq_failed("),
                         ("static void *evq_encode_thread(", "static void evq_stop(")):
                self.assertEqual(before[before.index(a):before.index(b)], after[after.index(a):after.index(b)])
            self.assertIn('qemu_opt_get_bool(opts, "evq-upload", false)', (up / "vnc.c").read_text())


if __name__ == "__main__":
    unittest.main()
