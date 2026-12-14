#!/usr/bin/env python3
"""Regression tests for QEMU arguments, device attribution and release verification."""
import importlib.util
import os
from pathlib import Path
from types import SimpleNamespace
import tempfile
import unittest
from unittest.mock import patch


spec = importlib.util.spec_from_file_location("cli", Path(__file__).with_name("workbench-vgpu3d.py"))
cli = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cli)


class HostTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name)
        self.args = SimpleNamespace(
            disk=self.root / "a,disk image", ovmf_code=self.root / "code", ovmf_vars=self.root / "vars",
            cdrom=self.root / "media", cpus=4, memory_mib=8192, machine="pc-q35-6.2", qemu="qemu", runtime_wrapper=None,
            state_dir=self.root / "sockets", render_node=Path("/dev/dri/by-path/card-render"),
            serial_log=self.root / "com1.log", install_display=False, dry_run=True)
        for file in (self.args.disk, self.args.ovmf_code, self.args.ovmf_vars, self.args.cdrom):
            file.touch()

    def test_qemu_argv(self):
        argv = cli.launch_command(self.args)
        self.assertIn("virtio-vga-gl,blob=true,hostmem=4G,venus=true", argv)
        self.assertIn("pc-q35-6.2,accel=kvm,memory-backend=ram", argv)
        self.assertIn("memory-backend-memfd,id=ram,size=8192M,share=on", argv)
        self.assertIn(f"if=ide,index=0,format=qcow2,file={self.root}/a,,disk image", argv)
        self.assertIn(f"unix:{self.args.state_dir}/vnc.sock", argv)
        self.assertIn(f"unix:{self.args.state_dir}/qmp.sock,server=on,wait=off", argv)
        self.assertIn(f"file,id=guestserial,append=on,path={self.args.serial_log}", argv)
        self.assertIn(f"if=ide,index=2,media=cdrom,readonly=on,format=raw,file={self.args.cdrom}", argv)
        self.assertFalse(self.args.state_dir.exists())

    def test_windows_reference_time(self):
        argv = cli.launch_command(self.args)
        self.assertEqual(argv[argv.index("-cpu") + 1], "host")
        self.args.hv_time = True
        argv = cli.launch_command(self.args)
        self.assertEqual(argv[argv.index("-cpu") + 1], "host,hv-time")

    def test_synthetic_timer_dependencies(self):
        self.args.hv_stimer = True
        for reference_clock in (False, True):
            self.args.hv_time = reference_clock
            argv = cli.launch_command(self.args)
            self.assertEqual(argv.count("-cpu"), 1)
            self.assertEqual(argv[argv.index("-cpu") + 1],
                             "host,hv-time,hv-vpindex,hv-synic,hv-stimer")
        self.assertEqual(argv.count("-cpu"), 1)

    def test_shader_cache_dry_run_and_runtime(self):
        self.args.nvidia_shader_cache = True
        with patch("builtins.print") as out:
            cli.launch(self.args)
        self.assertIn("__GL_SHADER_DISK_CACHE=1", out.call_args.args[0])
        cache = self.root / ".a,disk image.nvidia-cache"
        self.assertFalse(cache.exists())
        wrapper = self.root / "test-runtime"
        wrapper.write_text('#!/bin/sh\nset -eu\ntest "$__GL_SHADER_DISK_CACHE" = 1\n'
                           'test -d "$__GL_SHADER_DISK_CACHE_PATH"\n'
                           'touch "$__GL_SHADER_DISK_CACHE_PATH/observed"\n')
        wrapper.chmod(0o700)
        self.args.runtime_wrapper = str(wrapper)
        self.args.dry_run = False
        original = dict(os.environ)
        cli.launch(self.args)
        self.assertEqual(os.environ, original)
        self.assertTrue((cache / "observed").is_file())
        self.assertEqual(cache.stat().st_mode & 0o777, 0o700)
        cli.launch(self.args)  # A second process shares only this disk's cache.
        cache.chmod(0o755)
        with self.assertRaisesRegex(ValueError, "private"):
            cli.launch(self.args)

    def test_default_launch_leaves_shader_cache_alone(self):
        with patch("builtins.print") as out:
            cli.launch(self.args)
        self.assertNotIn("SHADER_DISK_CACHE", out.call_args.args[0])
        cache = self.root / ".a,disk image.nvidia-cache"
        cache.symlink_to(self.root)
        self.args.nvidia_shader_cache = True
        with self.assertRaisesRegex(ValueError, "private"):
            cli.launch(self.args)

    def test_temporary_install_display(self):
        self.args.install_display = True
        argv = cli.launch_command(self.args)
        self.assertEqual(argv[argv.index("-vga") + 1], "std")
        self.assertEqual(argv[argv.index("-display") + 1], "none")
        self.assertFalse(any("venus=true" in value for value in argv))

    def test_aliases_rejected(self):
        self.args.ovmf_vars.unlink()
        os.link(self.args.ovmf_code, self.args.ovmf_vars)
        with self.assertRaisesRegex(ValueError, "different files"):
            cli.launch_command(self.args)

    def test_foreground_runtime_and_collision(self):
        wrapper = self.root / "runtime wrapper"
        wrapper.write_text("#!/bin/sh\nexit 0\n")
        wrapper.chmod(0o700)
        self.args.runtime_wrapper = str(wrapper)
        self.args.dry_run = False
        cli.launch(self.args)
        self.assertEqual(self.args.state_dir.stat().st_mode & 0o777, 0o700)
        marker = self.args.state_dir / "qmp.sock"
        marker.write_text("keep")
        with self.assertRaisesRegex(ValueError, "already exists"):
            cli.launch(self.args)
        self.assertEqual(marker.read_text(), "keep")

    def test_device_extensions_must_match_selected_drm_node(self):
        device = """GPU0:
deviceName = Example GPU
deviceType = PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
hasRender = true
renderMajor = 226
renderMinor = 128
apiVersion = 1.3.1 (123)
timelineSemaphore = true
VK_EXT_external_memory_dma_buf : extension revision 1
VK_EXT_image_drm_format_modifier : extension revision 1
VK_KHR_external_memory_fd : extension revision 1
"""
        self.assertEqual(cli.gpu_name_for_node(device, 226, 128), "Example GPU")
        broken = device.replace("GPU0:", "GPU1:").replace("128", "129").replace("VK_KHR_external_memory_fd", "OTHER")
        with self.assertRaisesRegex(ValueError, "lacks VK_KHR_external_memory_fd"):
            cli.gpu_name_for_node(device + broken, 226, 129)

    def test_corrupt_offline_installer_leaves_no_media(self):
        self.args.output = self.root / "driver.iso"
        self.args.installer = self.args.disk
        self.args.runtime_installer = None
        with patch("shutil.which", return_value="xorriso"), self.assertRaisesRegex(ValueError, "SHA-256"):
            cli.media(self.args)
        self.assertFalse(self.args.output.exists())


if __name__ == "__main__":
    unittest.main()
