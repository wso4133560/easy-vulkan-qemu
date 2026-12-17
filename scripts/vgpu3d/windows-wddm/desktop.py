"""Watch a single interactive test and save independent QMP desktop references."""
import json
from pathlib import Path
import subprocess as sp
import time


class Monitor:
    def __init__(self, reader, writer):
        self.reader, self.writer = reader, writer
        if "QMP" not in json.loads(reader.readline()):
            raise RuntimeError("missing QMP greeting")
        self.command("qmp_capabilities")
        if self.command("query-name").get("name") != "EVQ-WDDM-LAB":
            raise RuntimeError("unexpected VM")

    def command(self, name, **args):
        self.writer.write(json.dumps({"execute": name, "arguments": args}).encode() + b"\n")
        self.writer.flush()
        while True:
            msg = json.loads(self.reader.readline())
            if "error" in msg:
                raise RuntimeError(msg["error"])
            if "return" in msg:
                return msg["return"]


def record(out, pid, monitor, running, *, gate=None, movie=None, log=None, serial=None):
    gate = gate or out / "desktop.record"
    movie = movie or out / "desktop.h264"
    log = log or out / "host.log"
    serial = serial or out / "guest.serial"
    start = b"SCENE_PROBE window"
    end = b"SCENE_RESULT="
    if movie.exists() or gate.exists():
        raise RuntimeError("need a new recording destination")
    while running():
        data = serial.read_bytes() if serial.exists() else b""
        if start in data:
            if end in data.split(start, 1)[1]:
                raise RuntimeError("window test already ended")
            break
        time.sleep(0.15)
    else:
        raise RuntimeError("VM exited before the window test")
    sampler = None
    last_shot = 0.0
    last = 0
    shots = 0
    limit = time.monotonic() + 120
    gate.touch(exist_ok=False)
    try:
        while running() and time.monotonic() < limit:
            if end in serial.read_bytes().split(start, 1)[-1]:
                break
            trace = log.read_bytes()
            count = trace.count(b"MEDIA frame=")
            # Wait for the application to start drawing before sampling the compositor.
            if count and b" op=106 vkCmdDraw" in trace:
                if sampler is None:
                    script = Path(__file__).resolve().parent.parent / "windows-venus/sample.ps1"
                    sampler = sp.Popen(["powershell.exe", "-NoProfile", "-File", script,
                                        "-RendererId", str(pid), "-OutputPath", out / "desktop.csv",
                                        "-Samples", "9"], creationflags=sp.CREATE_NO_WINDOW)
                if count > last and time.monotonic() >= last_shot and shots < 24:
                    monitor.command("screendump", filename=str((out / f"screen-{count:05d}.ppm").resolve()))
                    last, shots = count, shots + 1
                    last_shot = time.monotonic() + 0.85
            time.sleep(0.12)
    finally:
        gate.unlink(missing_ok=True)
        if sampler is not None and sampler.wait(timeout=40) != 0:
            raise RuntimeError("GPU sampling failed")
    if not movie.exists() or not movie.stat().st_size or not shots:
        raise RuntimeError("no desktop video or references")
    print(f"Desktop capture closed, {shots} QMP screenshots", flush=True)
