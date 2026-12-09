#!/usr/bin/env python3
"""Serve a native Vulkan dma-buf to ivshmem-doorbell and local Vulkan renderers."""
import argparse
import array
import atexit
import ctypes
from pathlib import Path
import mmap
import os
import selectors
import signal
import socket
import stat
import struct
import uuid

MAGIC = b"EVQDMAB1"

class VulkanExport(ctypes.Structure):
    _fields_ = [
        ("instance", ctypes.c_void_p),
        ("device", ctypes.c_void_p),
        ("memory", ctypes.c_uint64),
        ("fd", ctypes.c_int),
        ("memory_type", ctypes.c_uint32),
        ("device_uuid", ctypes.c_ubyte * 16),
    ]


def export_slab(size):
    api = ctypes.CDLL(str(Path(__file__).resolve().with_name("libevq-export.so")))
    pointer = ctypes.POINTER(VulkanExport)
    api.evq_open_export.argtypes = (pointer, ctypes.c_uint32)
    api.evq_open_export.restype = ctypes.c_int
    api.evq_close_export.argtypes = (pointer,)
    api.evq_close_export.restype = None
    state = VulkanExport()
    if api.evq_open_export(ctypes.byref(state), size):
        raise RuntimeError("Vulkan DMA_BUF export failed")
    atexit.register(api.evq_close_export, ctypes.byref(state))
    return state.fd, bytes(state.device_uuid), state.memory_type


def send_fd(connection, payload, fd):
    handles = array.array("i", [fd])
    sent = connection.sendmsg([payload], [(socket.SOL_SOCKET, socket.SCM_RIGHTS, handles)])
    if sent < len(payload):
        connection.sendall(payload[sent:])

def listen(directory, name, kind):
    path = os.path.join(directory, name)
    server = socket.socket(socket.AF_UNIX, kind)
    server.bind(path)
    os.chmod(path, 0o600)
    server.listen(16)
    return server

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", help="existing private directory (0700)")
    parser.add_argument("--size-mib", type=int, choices=(8, 64), default=8,
                        help="size of the DMA-BUF slab (default: 8)")
    args = parser.parse_args()
    size = args.size_mib * 1024 * 1024
    directory = os.path.abspath(args.directory)
    info = os.stat(directory)
    if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or stat.S_IMODE(info.st_mode) & 0o077:
        parser.error("socket directory must be owned by the process user with mode 0700")
    descriptor, device_uuid, memory_type = export_slab(size)
    if len(device_uuid) != 16 or os.fstat(descriptor).st_size != size:
        parser.error(f"export descriptor metadata does not describe a {args.size_mib} MiB Vulkan slab")
    cookie = uuid.uuid4().bytes
    packet = struct.pack("<8s16s16sII", MAGIC, cookie, device_uuid, memory_type, size)
    # Vulkan allocations have unspecified initial contents. Clear before exposing to the guest.
    with mmap.mmap(descriptor, size, flags=mmap.MAP_SHARED) as backing:
        backing[:] = bytes(size)
        backing[:24] = MAGIC + cookie
    select = selectors.DefaultSelector()
    sockets = []
    active_vm = None
    active_renderer = None

    def release_renderer():
        nonlocal active_renderer
        select.unregister(active_renderer)
        active_renderer.close()
        active_renderer = None

    def lease_closed():
        try:
            pending = active_renderer.recv(1, socket.MSG_PEEK | socket.MSG_DONTWAIT)
        except BlockingIOError:
            return False
        except ConnectionResetError:
            return True
        # The renderer never sends payloads. Consuming unexpected bytes avoids a busy loop.
        if pending:
            active_renderer.recv(4096)
        return not pending

    def stop(signum, frame):
        raise SystemExit(0)
    signal.signal(signal.SIGTERM, stop)
    try:
        for name,kind in [("renderer.sock",socket.SOCK_SEQPACKET),("qemu.sock",socket.SOCK_STREAM)]:
            server = listen(directory, name, kind)
            sockets.append((server,name))
            select.register(server,selectors.EVENT_READ,name)
        print("broker ready",directory,"cookie",cookie.hex(),"device",device_uuid.hex(),"type",memory_type,flush=True)
        while True:
            for key, _ in select.select():
                if key.data == "renderer-lease":
                    # This connection is the exclusive ownership token for this slab.
                    if key.fileobj is active_renderer and lease_closed():
                        release_renderer()
                    continue
                if key.data == "active":
                    try:
                        chunk = key.fileobj.recv(4096)
                    except ConnectionResetError:
                        chunk = b""
                    if not chunk:
                        print("QEMU disconnected",flush=True)
                        return
                    continue
                peer, _ = key.fileobj.accept()
                try:
                    _, uid, _ = struct.unpack("3i", peer.getsockopt(socket.SOL_SOCKET,socket.SO_PEERCRED,12))
                    if uid != os.getuid():
                        continue
                    if key.data == "renderer.sock":
                        if active_renderer is not None and lease_closed():
                            release_renderer()
                        if active_renderer is None:
                            send_fd(peer,packet,descriptor)
                            select.register(peer,selectors.EVENT_READ,"renderer-lease")
                            active_renderer = peer
                    elif active_vm is None:
                        # ivshmem v0: protocol version, own peer ID, then shared-memory FD.
                        for val in [0,0]:
                            peer.sendall(struct.pack("<q",val))
                        send_fd(peer,struct.pack("<q",-1),descriptor)
                        # One local vector supports the Windows ivshmem driver. Events are not needed to map BAR2.
                        event = os.eventfd(0,os.EFD_CLOEXEC)
                        try:
                            send_fd(peer,struct.pack("<q",0),event)
                        finally:
                            os.close(event)
                        select.register(peer,selectors.EVENT_READ,"active")
                        active_vm = peer
                        print("QEMU connected",flush=True)
                except (BrokenPipeError, ConnectionResetError) as error:
                    print("peer disconnected",error,flush=True)
                finally:
                    if peer is not active_vm and peer is not active_renderer:
                        peer.close()
    finally:
        select.close()
        if active_renderer is not None:
            active_renderer.close()
        if active_vm is not None:
            active_vm.close()
        for server,name in sockets:
            server.close()
            os.unlink(os.path.join(directory,name))

if __name__ == "__main__":
    main()
