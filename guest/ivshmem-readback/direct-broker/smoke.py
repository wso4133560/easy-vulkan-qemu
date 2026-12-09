"""Run a stock QEMU/KVM + second-process Vulkan BAR round trip."""
import mmap
import os
from pathlib import Path
import socket
import struct
import subprocess
import sys
import tempfile
import time

BASE = Path(__file__).resolve().parent
MIB = 1 << 20
ICD = "/usr/share/vulkan/icd.d/nvidia_icd.json"


def until(ready, description):
    deadline = time.monotonic() + 8.0
    while not ready():
        if time.monotonic() >= deadline:
            raise RuntimeError("Timed out waiting for " + description)
        time.sleep(0.02)


def connect(path):
    connection = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    connection.settimeout(3.0)
    connection.connect(str(path))
    return connection


def receive_slab(connection):
    packet, ancillary, flags, _ = connection.recvmsg(64, socket.CMSG_SPACE(4))
    assert not (flags & (socket.MSG_CTRUNC | socket.MSG_TRUNC))
    assert len(packet) == 48 and packet[:8] == b"EVQDMAB1"
    assert len(ancillary) == 1
    level, kind, handle = ancillary[0]
    assert (level, kind) == (socket.SOL_SOCKET, socket.SCM_RIGHTS)
    descriptor = struct.unpack("i", handle)[0]
    memory_type, size = struct.unpack_from("<II", packet, 40)
    assert size == 8 * MIB and os.fstat(descriptor).st_size == size
    return descriptor, memory_type, size, packet


def exercise(work, env):
    renderer = work / "renderer.sock"
    until((work / "qemu.sock").exists, "broker")
    with connect(renderer) as first:
        fd, _, _, _ = receive_slab(first)
        os.close(fd)
        with connect(renderer) as duplicate:
            assert duplicate.recv(1) == b""
    with connect(renderer) as client:
        fd, memory_type, size, packet = receive_slab(client)
        print("exclusive renderer lease rejected a second client and reopened after release", flush=True)
        try:
            with mmap.mmap(fd, size) as view:
                assert view[:24] == packet[:24]
                guestlog = work / "guest.log"
                command = [
                    "qemu-system-x86_64", "-machine", "q35,accel=kvm", "-cpu", "host",
                    "-m", "128M", "-nodefaults", "-display", "none", "-serial", "none",
                    "-monitor", "none", "-no-reboot", "-kernel", str(BASE / "guest.elf"),
                    "-debugcon", "file:" + str(guestlog),
                    "-chardev", f"socket,id=vkdirect,path={work}/qemu.sock",
                    "-device", "ivshmem-doorbell,id=vkbar,chardev=vkdirect,vectors=1,addr=05",
                ]
                with subprocess.Popen(command) as vm:
                    try:
                        offset = 4 * MIB
                        until(lambda: struct.unpack_from("<I", view, offset)[0] == 0x771bcafe,
                              "guest BAR2 write")
                        print(guestlog.read_text(), end="", flush=True)
                        subprocess.run(
                            [str(BASE / "import-check"), str(memory_type), str(size)],
                            pass_fds=(fd,), env={**env, "EVQ_SHARED_FD": str(fd)}, check=True,
                        )
                        until(lambda: struct.unpack_from("<I", view, offset + 8)[0] == 0xe7a44b2d,
                              "vCPU acknowledgement")
                        print("QEMU vCPU observed imported GPU copy and acknowledged 0xe7a44b2d", flush=True)
                    finally:
                        vm.terminate()
                        vm.wait(timeout=4)
        finally:
            os.close(fd)


def main():
    env = {**os.environ, "VK_DRIVER_FILES": ICD, "VK_ICD_FILENAMES": ICD}
    with tempfile.TemporaryDirectory(prefix="evq-direct-smoke-") as work:
        with subprocess.Popen([sys.executable, str(BASE / "broker.py"), work], env=env) as broker:
            try:
                exercise(Path(work), env)
            finally:
                broker.terminate()
                broker.wait(timeout=4)


if __name__ == "__main__":
    main()
