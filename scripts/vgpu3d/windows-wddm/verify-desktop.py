"""Validate a completed DWM desktop capture with independent guest-screen evidence."""
import csv
import json
from pathlib import Path
import re
import subprocess as sp
import sys

import numpy as np
from PIL import Image
from verify import require


def pattern(rgb):
    # Actual screen coordinates in the 1024x768 lab desktop. Avoid lossy edges.
    for x, y in ((168,144), (272,144), (168,272), (272,272)):
        values = rgb[y-3:y+4,x-3:x+4].mean(axis=(0,1))
        if tuple(values > 127) != (x < 208, y < 208, False):
            return None
    stripe = rgb[144,80:156,2] > 127
    edge = int(stripe.sum())
    if edge > 61 or not stripe[:edge].all() or stripe[edge:].any():
        return None
    return edge


def decode(path, frame_count, references):
    info = json.loads(sp.check_output(["ffprobe", "-v", "error", "-select_streams", "v:0",
                                      "-show_entries", "stream=codec_name,width,height", "-of", "json", path]))
    require(info["streams"] == [dict(codec_name="h264", width=1024, height=768)], "not a desktop H.264 stream")
    frame_size = 1024 * 768 * 3
    matches = {}
    edges = []
    # A screenshot can lag the just-submitted encoder texture by a few frames.
    # Compare per region so that an unchanged desktop cannot hide a blank app.
    zones = [(slice(0,80), slice(0,1024)), (slice(720,768), slice(0,1024)),
             (slice(80,336), slice(80,336)), (slice(336,720), slice(0,1024))]
    with sp.Popen(["ffmpeg", "-nostdin", "-v", "error", "-xerror", "-i", path,
                   "-pix_fmt", "rgb24", "-f", "rawvideo", "-"], stdout=sp.PIPE) as decoder:
        for i in range(1, frame_count+1):
            raw = decoder.stdout.read(frame_size)
            require(len(raw) == frame_size, f"missing decoded desktop frame {i}")
            frame = np.frombuffer(raw, np.uint8).reshape(768,1024,3)
            edge = pattern(frame)
            if edge is None:
                continue
            edges.append(edge)
            for num, ref in references.items():
                if abs(i-num) > 3 or abs(edge-ref[0]) > 1:
                    continue
                errors = [float(np.abs(frame[z].astype(np.int16) - ref[1][z]).mean()) for z in zones]
                score = max(errors)
                if score <= 20 and score < matches.get(num, (100,))[0]:
                    matches[num] = (round(score, 3), i)
        require(not decoder.stdout.read(1) and decoder.wait() == 0, "extra frames or decoder error")
    require(len(edges) >= 12 and len(set(edges)) >= 6, "missing moving window")
    require(len(matches) >= max(3, (len(references)*3+3)//4), "desktop screenshots do not match")
    return dict(decoded=frame_count, window_frames=len(edges), edge_positions=len(set(edges)),
                verified_screens=len(matches), max_region_mae=max(v[0] for v in matches.values()),
                reference_to_frame={k: v[1] for k,v in matches.items()})


def check(out):
    pid = int((out / "qemu.pid").read_text(encoding="utf-8-sig"))
    host = (out / "host.log").read_text(errors="replace")
    guest = (out / "guest.serial").read_bytes().decode("ascii", errors="replace")
    require(not re.search(r"LAB reject|failed=1|WDDM unsupported|MEDIA (error|start failed|encoder stopped|timeout|capture queue full)", host),
            "renderer rejected a command")
    window = guest.split("SCENE_PROBE window")
    require(len(window) == 2, "expected one window test")
    test = window[1].split("SCENE_PROBE")[0]
    displays = re.findall(r"^DISPLAY .+", test, re.M)
    require(len(displays)==1 and "VEN_1AF4&DEV_1050" in displays[0] and
            "primary=1 origin=0,0 size=1024x768" in displays[0], "not a single VirtIO primary")
    require("DXGI_PRESENT count=80 edge_period=16" in test and "SCENE_RESULT=0" in test, "guest Present failed")
    require(re.search(r"OUTPUT id=\d+ size=1024x768 backing=[1-9]\d*", host), "missing framebuffer backing")
    dwms = re.findall(r"LAB ctx=(\d+) app=dwm\.exe", host, re.I)
    require(len(dwms) == 1, "DWM restart or no DWM")
    ctx = dwms[0]
    require(f"source=dwm ctx={ctx} size=1024x768" in host and
            re.search(fr"LAB ctx={ctx} .* vkCmdDrawIndexed", host), "no DWM source")
    done = re.search(fr"LAB ctx={ctx} completed_submits=(\d+) failed=0", host)
    require(done and int(done[1])>0, "no clean DWM completion")
    scene = re.search(r"LAB ctx=(\d+) app=scene\.exe", host)
    require(scene and f"LAB ctx={scene[1]} vkCreateDevice result=0" in host, "no app device")
    ids = set(re.findall(fr"LAB ctx={scene[1]} shared export resource=(\d+)", host))
    ids &= set(re.findall(fr"LAB ctx={ctx} shared import resource=(\d+)", host))
    require(len(ids) == 2, "DWM did not import the swap chain")
    copies = re.findall(fr"DESKTOP ctx={ctx} source=\d+ dirty=(\d+x\d+)", host)
    partial = sum(size!="1024x768" for size in copies)
    require(partial > 0, "missing partial updates")
    movie = out / "desktop.h264"
    packets = re.findall(r"MEDIA frame=(\d+) DX11 NV12 AVC bytes=(\d+)", host)
    count = len(packets)
    require(count and count <= len(copies) and [int(i) for i,_ in packets]==list(range(1,count+1)),
            "capture sequence")
    require(sum(int(n) for _,n in packets)==movie.stat().st_size, "truncated stream")
    adapter = re.search(fr"MEDIA pid={pid} AMD 1002:15bf luid=([0-9a-f]+):([0-9a-f]+)", host)
    require(adapter, "missing AMD encoder")
    prefix = f"pid_{pid}_luid_0x{adapter[1]}_0x{adapter[2]}_"
    with (out / "desktop.csv").open(encoding="utf-8-sig", newline="") as stream:
        data = list(csv.DictReader(stream))
    gpu = {}
    for engine in ("3d", "video codec"):
        values = [float(r["Percent"]) for r in data if r["InstanceName"].startswith(prefix)
                  and "engtype_"+engine in r["InstanceName"].lower()]
        require(len(values)>=9 and max(values)>0, f"no counters for {engine}")
        gpu[engine] = dict(positive=sum(v>0 for v in values), peak_percent=max(values))
    refs = {}
    files = sorted(out.glob("screen-*.ppm"))
    for path in files:
        with Image.open(path) as im:
            require(im.size==(1024,768), "wrong QMP desktop dimensions")
            rgb = np.array(im.convert("RGB"))
            edge = pattern(rgb)
            if edge is not None:
                refs[int(path.stem.split("-")[1])] = (edge, rgb)
    require(len(refs)>=3 and len(set(v[0] for v in refs.values()))>=2, "static or incorrect screen references")
    return dict(pid=pid, dwm_ctx=ctx, dwm_submits=int(done[1]), swap_resources=sorted(ids),
                partial_copies=partial, screenshots=len(files), screenshots_with_window=len(refs),
                gpu=gpu, **decode(movie, count, refs))


if __name__ == "__main__":
    print(json.dumps(check(Path(sys.argv[1])), indent=2))
