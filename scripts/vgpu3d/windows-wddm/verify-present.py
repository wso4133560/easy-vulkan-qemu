"""Check one isolated boot with window then share, without trusting Present alone."""
import csv
import json
from pathlib import Path
import re
import subprocess
import sys

from verify import require


def decode(path):
    # Only the validation step uses CPU pixels. Capture writes Annex B directly.
    raw = subprocess.check_output(["ffmpeg", "-nostdin", "-v", "error", "-xerror", "-i", path,
                                   "-frames:v", "81", "-pix_fmt", "rgb24", "-f", "rawvideo", "-"])
    stride = 256 * 256 * 3
    require(len(raw) == 80 * stride, "wrong decoded frame count or dimensions")
    for frame in range(80):
        start = frame * stride
        edge = 4 * (frame % 16)
        for y in (48, 96, 160, 208):
            pos = start + y * 256 * 3
            row = raw[pos:pos + 768]
            # Lossy 4:2:0. Check the full strip and both quadrants on each sampled row.
            for x in range(256):
                r, g, b = row[x * 3:x * 3 + 3]
                expected = (edge <= x < 128, x >= edge and y < 128, x < edge)
                require((r > 127, g > 127, b > 127) == expected, f"wrong color frame={frame} x={x} y={y}")
    return 80


def check(folder):
    host = (folder / "host.log").read_text(errors="replace")
    guest = (folder / "guest.serial").read_bytes().decode("ascii", errors="replace")
    pid = int((folder / "qemu.pid").read_text(encoding="utf-8-sig"))
    require(not re.search(r"LAB reject|failed=1|WDDM unsupported|MEDIA (error|start failed|encoder stopped|timeout|capture queue full)", host),
            "failed renderer operation")
    require(guest.count("SCENE_PROBE") == 2 and guest.count("SCENE_RESULT=0") == 2, "guest test count")
    window, share = guest.split("SCENE_PROBE window", 1)[1].split("SCENE_PROBE share", 1)
    require("DXGI_PRESENT count=80 edge_period=16" in window and "adapter=1af4:1050" in window, "guest swap chain")
    require(len(set(re.findall(r"adapter=1af4:1050 pid=(\d+)", share))) == 2 and "SHARE child exit=0" in share
            and share.count("readback pixels=65536 errors=0") == 2, "guest shared pixels")
    dwms = re.findall(r"LAB ctx=(\d+) app=dwm\.exe", host, re.I)
    clients = re.findall(r"LAB ctx=(\d+) app=scene\.exe", host, re.I)
    require(len(dwms) == 1 and len(clients) == 3, "expected one DWM and three scene contexts")
    dwm, scene, parent, child = dwms + clients
    done = dict(re.findall(r"LAB ctx=(\d+) completed_submits=(\d+) failed=0", host))
    for ctx in dwms + clients:
        require(int(done.get(ctx, 0)) > 0 and f"LAB ctx={ctx} vkCreateDevice result=0" in host, f"ctx={ctx} incomplete")
    require(re.search(fr"LAB ctx={dwm} .* vkCmdDrawIndexed", host) and
            len(re.findall(fr"LAB ctx={scene} .* vkCmdDraw\b", host)) == 80, "missing DWM or window draws")

    def common(src, dst):
        sent = set(re.findall(fr"LAB ctx={src} shared export resource=(\d+) bytes=266240", host))
        received = set(re.findall(fr"LAB ctx={dst} shared import resource=(\d+)", host))
        return sorted(sent & received)

    swap, shared = common(scene, dwm), common(parent, child)
    require(len(swap) == 2 and len(shared) == 1, "resource ids do not match")
    match = re.search(fr"MEDIA pid={pid} AMD 1002:15bf luid=([0-9a-f]+):([0-9a-f]+)", host)
    require(match and "MEDIA Vulkan imported D3D11 KMT" in host, "missing DX11 import")
    high, low = match.groups()
    frames = re.findall(r"MEDIA frame=(\d+) DX11 NV12 AVC bytes=(\d+)", host)
    require([int(i) for i, n in frames] == list(range(1, 81)), "media sequence")
    movie = folder / "window.h264"
    require(sum(int(n) for i, n in frames) == movie.stat().st_size, "truncated stream")
    with (folder / "window.csv").open(encoding="utf-8-sig", newline="") as f:
        rows = list(csv.DictReader(f))
    samples = {}
    for engine in ("3d", "video codec"):
        values = [float(r["Percent"]) for r in rows if
                  r["InstanceName"].startswith(f"pid_{pid}_luid_0x{high}_0x{low}_") and
                  "engtype_" + engine in r["InstanceName"].lower()]
        require(values and max(values) > 0, "no GPU activity for " + engine)
        samples[engine] = dict(positive=sum(v > 0 for v in values), peak_percent=max(values))
    shots = list(folder.glob("screen-*.png"))
    if shots:
        from PIL import Image
        widths = set()
        for shot in shots:
            with Image.open(shot) as im:
                im = im.convert("RGB")
                # QMP thumbnail of the 1024x768 lab console.
                px = lambda x, y: im.getpixel((round((80+x)*im.width/1024), round((80+y)*im.height/768)))
                for x, y in ((88, 64), (192, 64), (88, 192), (192, 192)):
                    require(tuple(v > 127 for v in px(x, y)) == (x < 128, y < 128, False), "missing desktop pattern")
                widths.add(sum(px(x, 64)[2] > 127 for x in range(2, 76)))
        require(len(widths) >= 2, "no visible movement in desktop screenshots")
    return dict(pid=pid, submits=done, swap_resources=swap, parent_child_resource=shared,
                decoded_frames=decode(movie), desktop_screenshots=len(shots), gpu=samples)


if __name__ == "__main__":
    print(json.dumps(check(Path(sys.argv[1])), indent=2))
