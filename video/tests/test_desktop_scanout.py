"""Private Windows primary-to-EGL transport and copy-free encoder handoff."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
QE = ROOT / "patches/qemu_display"
GL = QE / "gl"
DXGI = "src/virtio/neptune/triton/tritonDxgi.c"


def load(path):
    spec = importlib.util.spec_from_file_location("evq_test_scanout", path)
    obj = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(obj)
    return obj


class TestDesktopScanout(unittest.TestCase):
    def test_requires_paired_upload_module(self):
        with tempfile.TemporaryDirectory() as tmp:
            dest = Path(tmp) / "bad"
            result = subprocess.run(
                [sys.executable, QE / "prepare.py", tmp, dest, "--scanout"],
                capture_output=True, text=True,
            )
            self.assertEqual(result.returncode, 2)
            self.assertIn("--scanout requires --upload", result.stderr)
            self.assertFalse(dest.exists())

    def test_encoder_and_output_recipe_not_replaced(self):
        prepare = load(QE / "prepare.py")
        expected = prepare.SCANOUT_OUTPUT
        self.assertEqual(set(expected), {"egl-headless.c", "evq_egl.inc",
                         "evq_scanout.h", "evq_upload.h", "evq_vnc_gl.inc",
                         "virtio-gpu-virgl.c", "vnc.c", "vnc.h"})
        self.assertEqual(expected["evq_scanout.h"],
                         hashlib.sha256((GL / "evq_scanout.h").read_bytes()).hexdigest())

    @unittest.skipUnless(os.name == "posix", "Linux private guest build")
    def test_private_guest_staging_isolated_and_pinned(self):
        guest = load(GL / "build-scanout-umd.py")
        triton = ROOT / "video/guest/triton"
        before = (triton / "sources.json").read_bytes()
        digest = json.loads(before)["after"][DXGI]
        patch_name, expected = guest.RECIPES[digest]
        original = (triton / patch_name).read_bytes()
        with tempfile.TemporaryDirectory() as root:
            dst, result = guest.stage(ROOT / "video", Path(root))
            private = json.loads((dst / "sources.json").read_bytes())
            self.assertEqual(result, expected)
            self.assertEqual(private["after"][DXGI], expected)
            private["after"][DXGI] = digest
            self.assertEqual(private, json.loads(before))
            self.assertEqual((dst / patch_name).read_bytes(),
                             original + b"\n" + (GL / "scanout-gate.patch").read_bytes())
        self.assertEqual(before, (triton / "sources.json").read_bytes())
        self.assertEqual(original, (triton / patch_name).read_bytes())

    @unittest.skipUnless(os.name == "posix", "Linux private guest build")
    def test_guest_recipes_require_their_own_last_patch(self):
        guest = load(GL / "build-scanout-umd.py")
        self.assertEqual({name for name, _ in guest.RECIPES.values()},
                         {"triton-ddi.patch", "recycle.patch"})
        with tempfile.TemporaryDirectory() as root:
            tmp = Path(root)
            video = tmp / "video"
            src = video / "guest/triton"
            src.mkdir(parents=True)
            manifest = src / "sources.json"
            for digest, (name, expected) in guest.RECIPES.items():
                manifest.write_text(json.dumps({"after": {DXGI: digest}}))
                with self.assertRaisesRegex(ValueError, "missing Triton patch"):
                    guest.stage(video, tmp / ("missing-" + name))
                (src / name).write_bytes(b"original")
                dst, result = guest.stage(video, tmp / ("copy-" + name))
                self.assertEqual(result, expected)
                self.assertEqual((dst / name).read_bytes(),
                                 b"original\n" + (GL / "scanout-gate.patch").read_bytes())
                self.assertEqual((src / name).read_bytes(), b"original")
            manifest.write_text(json.dumps({"after": {DXGI: "unrecognized"}}))
            with self.assertRaisesRegex(ValueError, "unverified Triton"):
                guest.stage(video, tmp / "unknown")

    @unittest.skipUnless(os.environ.get("EVQ_TEST_QEMU_11_1_4"), "set EVQ_TEST_QEMU_11_1_4")
    def test_generated_overlay_preserves_output_and_guards_layout(self):
        with tempfile.TemporaryDirectory() as tmp:
            old, new = Path(tmp) / "old", Path(tmp) / "new"
            for dest, extra in ((old, []), (new, ["--scanout"])):
                subprocess.run([sys.executable, QE / "prepare.py",
                                os.environ["EVQ_TEST_QEMU_11_1_4"], dest, "--h264",
                                "--flow", "--gl-texture", "--upload", *extra],
                               check=True, stdout=subprocess.PIPE)
            changes = {p.name for p in new.iterdir()
                       if not (old / p.name).is_file() or p.read_bytes() != (old / p.name).read_bytes()}
            self.assertEqual(changes, set(load(QE / "prepare.py").SCANOUT_OUTPUT))
            self.assertFalse((old / "evq_scanout.h").exists())
            for name in ("evq_async.inc", "evq_nvenc.c", "evq_flow.h", "vnc-jobs.c"):
                self.assertEqual((new / name).read_bytes(), (old / name).read_bytes())
            # Only the two new private VNC option definitions and admission
            # checks may differ. In particular, leave VNC output untouched.
            vnc = (new / "vnc.c").read_text()
            for name in ("evq-scan-cache", "evq-scan-fence"):
                self.assertIn(f'qemu_opt_get_bool(opts, "{name}", false)', vnc)
            self.assertIn("evq-scan-fence require evq-upload", vnc)
            for start, end in (('            .name = "evq-scan-cache",',
                                '            .name = "evq-upload",'),
                               ('    vd->evq_scan_cache =', '    vd->evq_submit =')):
                a = vnc.index(start)
                vnc = vnc[:a] + vnc[vnc.index(end, a):]
            self.assertEqual(vnc, (old / "vnc.c").read_text())
            host = (new / "egl-headless.c").read_text()
            self.assertIn('g_strcmp0(g_getenv("EVQ_LINEAR_SCANOUT"), "1") == 0', host)
            self.assertIn("qemu_dmabuf_get_num_planes(dmabuf) != 1", host)
            self.assertIn("nf < 1 || ns < 1 || no < 1", host)
            self.assertIn("qemu_egl_rn_ctx", host)
            if os.name == "posix" and shutil.which("cc"):
                subprocess.run([sys.executable, GL / "verify_2d.py", new], check=True,
                               stdout=subprocess.PIPE)

    @unittest.skipUnless(os.environ.get("EVQ_TEST_LINEAR_NVIDIA") == "1",
                         "requires one NVIDIA GPU with Vulkan and desktop EGL")
    @unittest.skipUnless(os.environ.get("EVQ_TEST_QEMU_11_1_4"), "set EVQ_TEST_QEMU_11_1_4")
    def test_vulkan_linear_to_external_gl_pixels(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / "scanout"
            overlay = Path(tmp) / "overlay"
            subprocess.run([sys.executable, QE / "prepare.py", os.environ["EVQ_TEST_QEMU_11_1_4"],
                            overlay, "--h264", "--flow", "--gl-texture", "--upload", "--scanout"],
                           check=True, stdout=subprocess.PIPE)
            flags = subprocess.check_output(
                ["pkg-config", "--cflags", "--libs", "glib-2.0", "epoxy", "gbm",
                 "libdrm", "vulkan"], text=True,
            ).split()
            subprocess.run(["cc", "-O2", "-Wall", "-Werror", "-I", overlay,
                            GL / "scanout-test.c",
                            *flags, "-o", exe], check=True)
            out = subprocess.check_output([exe], stderr=subprocess.STDOUT, timeout=20, text=True)
            self.assertIn("imports=120 sampled=120 errors=0", out)
            self.assertIn("RGBA 255 64 128 255 err=0", out)
            self.assertIn("PASS 264 changing pixels", out)
            self.assertIn("PASS pin close, failed pin, timeout and failed wait recovery", out)
            self.assertIn("cache=1 fence=1 imports=6 hits=60 evictions=2", out)


if __name__ == "__main__":
    unittest.main()
