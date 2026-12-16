"""Exercise paced RFB on a private paused VM without disks or networking."""
import argparse
from contextlib import ExitStack
import hashlib
from pathlib import Path
import select
import socket
import statistics
import struct
import subprocess
import tempfile
import time


class Screen:
    def __init__(self, path, stack):
        self.sock = stack.enter_context(socket.socket(socket.AF_UNIX))
        self.sock.settimeout(5)
        self.sock.connect(path)
        self.fp = stack.enter_context(self.sock.makefile("rb",buffering=0))
        if not self.read(12).startswith(b"RFB 003."):
            raise ValueError("not RFB")
        self.sock.sendall(b"RFB 003.008\n")
        if 1 not in self.read(self.read(1)[0]):
            raise ValueError("missing local transport")
        self.sock.sendall(b"\x01")
        if self.read(4) != bytes(4):
            raise ValueError("unexpected handshake")
        self.sock.sendall(b"\x01")
        self.w,self.h = struct.unpack(">HH",self.read(4))
        self.read(16)
        self.read(struct.unpack(">I",self.read(4))[0])
        self.sock.sendall(bytes(4)+struct.pack(">BBBBHHHBBBxxx",32,24,0,1,255,255,255,16,8,0))
        self.sock.sendall(struct.pack(">BBHi",2,0,1,0))

    def read(self,n):
        out=bytearray()
        while len(out)<n:
            data=self.fp.read(n-len(out))
            if not data:
                raise EOFError("RFB ended")
            out.extend(data)
        return bytes(out)

    def request(self,incremental=False):
        self.sock.sendall(struct.pack(">BBHHHH",3,incremental,0,0,self.w,self.h))

    def frame(self):
        kind,_,rects=struct.unpack(">BBH",self.read(4))
        if kind or not rects or self.w*self.h>4096*4096:
            raise ValueError("invalid frame")
        frame=bytearray(self.w*self.h*4)
        written=bytearray(self.w*self.h)
        for _ in range(rects):
            x,y,w,h,encoding=struct.unpack(">HHHHi", self.read(12))
            if encoding or not w or not h or x+w>self.w or y+h>self.h:
                raise ValueError("invalid raw region")
            data=self.read(w*h*4)
            for r in range(h):
                pos=(y+r)*self.w+x
                frame[4*pos:4*(pos+w)]=data[4*r*w:4*(r+1)*w]
                written[pos:pos+w]=b"\x01"*w
        if not all(written):
            raise ValueError("incomplete refresh")
        return hashlib.sha256(frame).hexdigest()

    def quiet(self,seconds):
        if select.select([self.sock],[],[],seconds)[0]:
            raise ValueError("unexpected data without a request")


def run(qemu, firmware, accel, paced):
    with tempfile.TemporaryDirectory(prefix="pace-") as tmp, ExitStack() as stack:
        sock=str(Path(tmp)/"vnc")
        args=[str(qemu),"-S","-nodefaults","-no-user-config","-machine",f"pc,accel={accel}",
              "-m","64","-display","none","-vga","std","-nic","none",
              "-vnc",f"unix:{sock},evq-refresh={paced}"]
        if firmware:
            args.extend(["-L",str(firmware)])
        vm=subprocess.Popen(args, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL)
        def stop():
            vm.terminate()
            try:
                vm.wait(timeout=5)
            except subprocess.TimeoutExpired:
                vm.kill()
                vm.wait()
        stack.callback(stop)
        for _ in range(200):
            if vm.poll() is not None:
                raise ValueError("QEMU startup failed")
            if Path(sock).is_socket():
                break
            time.sleep(.02)
        slow=Screen(sock,stack)
        fast=Screen(sock,stack)
        fast.quiet(.25)
        slow.request()
        fast.request()
        ref=fast.frame()
        times=[]
        for _ in range(4):
            fast.quiet(.16)
            t=time.monotonic()
            fast.request()
            if fast.frame()!=ref:
                raise ValueError("unexpected pixel change in paused VM")
            times.append(1000*(time.monotonic()-t))
        if slow.frame()!=ref:
            raise ValueError("slow client received different pixels")
        fast.request(incremental=True)
        fast.quiet(.25)
        print(f"{paced} {fast.w}x{fast.h} request_ms={statistics.median(times):.2f} sha256={ref}")
        return ref


if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("qemu",type=Path)
    parser.add_argument("--firmware",type=Path)
    parser.add_argument("--accel",choices=("kvm","tcg"),default="kvm")
    args=parser.parse_args()
    if run(args.qemu,args.firmware,args.accel,"off")!=run(args.qemu,args.firmware,args.accel,"on"):
        raise SystemExit("source image changed")

