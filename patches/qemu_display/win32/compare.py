"""Compare Raw and EVQ1 on a stationary, isolated Windows QEMU console."""
import argparse
import ctypes as ct
from ctypes import wintypes as wt
import hashlib
import socket
import struct
import time

EVQ = 0x45565131
CAP = 33 * 1024 * 1024


def shared_bytes(identifier, seq, size):
    if not 8 <= size <= CAP or seq & 1:
        raise ValueError('invalid size or sequence')
    kernel = ct.WinDLL('kernel32', use_last_error=True)
    op = kernel.OpenFileMappingW
    op.argtypes, op.restype = [wt.DWORD, wt.BOOL, wt.LPCWSTR], wt.HANDLE
    view = kernel.MapViewOfFile
    view.argtypes, view.restype = [wt.HANDLE, wt.DWORD, wt.DWORD, wt.DWORD, ct.c_size_t], ct.c_void_p
    kernel.CloseHandle.argtypes = [wt.HANDLE]
    kernel.UnmapViewOfFile.argtypes = [ct.c_void_p]
    h = op(4, False, 'Local\\EVQ1-' + identifier.hex())
    if not h:
        raise ct.WinError(ct.get_last_error())
    try:
        p = view(h, 4, 0, 0, CAP)
        if not p:
            raise ct.WinError(ct.get_last_error())
        try:
            data = ct.string_at(p, size)
            if int.from_bytes(data[:4], 'little') != seq or ct.c_uint32.from_address(p).value != seq:
                raise ValueError('stale sequence')
            return data
        finally:
            kernel.UnmapViewOfFile(p)
    finally:
        kernel.CloseHandle(h)


class Viewer:
    def __init__(self, port, shared):
        self.sock = socket.create_connection(('127.0.0.1', port), 6)
        self.f = self.sock.makefile('rb')
        self.total = 0
        self.shared = shared
        if self.read(12) != b'RFB 003.008\n':
            raise ValueError('expected RFB 3.8')
        self.sock.sendall(b'RFB 003.008\n')
        if 1 not in self.read(self.read(1)[0]):
            raise ValueError('expected loopback test server')
        self.sock.sendall(b'\x01')
        if self.read(4) != bytes(4):
            raise ValueError('handshake failed')
        self.sock.sendall(b'\x01')
        self.w, self.h, length = struct.unpack('>HH16xI', self.read(24))
        if not (0 < self.w <= 5120 and 0 < self.h <= 4096 and length <= 4096):
            raise ValueError('invalid desktop')
        self.name = self.read(length)
        self.pixels = bytearray(self.w * self.h * 4)
        self.sock.sendall(bytes.fromhex('000000002018000100ff00ff00ff100800000000'))
        self.sock.sendall(struct.pack('>BxHII', 2, 2, EVQ, 0) if shared else struct.pack('>BxHI', 2, 1, 0))

    def close(self):
        self.f.close()
        self.sock.close()

    def read(self, n):
        data = self.f.read(n)
        if len(data) != n:
            raise EOFError
        self.total += n
        return data

    def request(self, incremental):
        self.sock.sendall(struct.pack('>BB4H', 3, incremental, 0, 0, self.w, self.h))

    def blit(self, x, y, w, h, raw):
        if not w or not h or x+w > self.w or y+h > self.h or len(raw) != w*h*4:
            raise ValueError('invalid rectangle')
        for row in range(h):
            pos = ((y + row) * self.w + x) * 4
            self.pixels[pos:pos + w*4] = raw[row*w*4:(row+1)*w*4]

    def receive(self):
        start = self.total
        if self.read(1) != b'\0':
            raise ValueError('expected framebuffer update')
        n, = struct.unpack('>xH', self.read(3))
        if not n:
            raise ValueError('empty update')
        payload = 0
        for _ in range(n):
            x, y, w, h, enc = struct.unpack('>4HI', self.read(12))
            if not self.shared and enc == 0:
                self.blit(x, y, w, h, self.read(w*h*4))
                payload += w*h*4
            elif self.shared and enc == EVQ and n == 1:
                key, seq, size = struct.unpack('>16sII', self.read(24))
                self.identifier = key
                data = shared_bytes(key, seq, size)
                count, = struct.unpack_from('<I', data, 4)
                offset = 8
                for _ in range(count):
                    x, y, w, h = struct.unpack_from('<4H', data, offset)
                    offset += 8
                    self.blit(x, y, w, h, data[offset:offset+w*h*4])
                    offset += w*h*4
                    payload += w*h*4
                if not count or offset != size:
                    raise ValueError('bad mapping length')
            else:
                raise ValueError(f'unexpected encoding {enc:#x}, shared={self.shared}')
        digest = hashlib.sha256(self.pixels).hexdigest()
        return dict(wire=self.total-start, pixels=payload, sha256=digest)


def compare(raw, shared, incremental=False):
    for viewer in (raw, shared):
        viewer.request(incremental)
    a, b = raw.receive(), shared.receive()
    print('incremental' if incremental else 'full', a, b, flush=True)
    if a['sha256'] != b['sha256'] or b['wire'] != 40:
        raise ValueError('pixel mismatch or incorrect notice length')


def check_winpe(raw, shared, port):
    expected = b'QEMU (EVQ-SHM-TEST)'
    if raw.name != expected or shared.name != expected:
        raise ValueError('Tab input requires an isolated EVQ-SHM-TEST guest')
    other = Viewer(port, True)
    try:
        other.request(False)
        if (other.name != expected or
                other.receive()['sha256'] != hashlib.sha256(shared.pixels).hexdigest() or
                other.identifier == shared.identifier):
            raise ValueError('shared viewers must have identical pixels and distinct mappings')
    finally:
        other.close()
    for _ in range(4):
        for pressed in (1, 0):
            shared.sock.sendall(struct.pack('>BBxxI', 4, pressed, 0xff09))
            time.sleep(.05)
        time.sleep(.45)
        compare(raw, shared, True)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('port', type=int)
    p.add_argument('--winpe-tabs', action='store_true',
                   help='check isolation and send four Tabs to EVQ-SHM-TEST on the WinPE language page')
    args = p.parse_args()
    raw, shared = Viewer(args.port, False), Viewer(args.port, True)
    try:
        print(raw.name, raw.w, raw.h)
        compare(raw, shared)
        if args.winpe_tabs:
            check_winpe(raw, shared, args.port)
    finally:
        raw.close()
        shared.close()
