"""Cross-check a completed interactive readback against the QEMU trace and PID counters."""
import csv
import json
from pathlib import Path
import re
import sys


def require(ok, detail):
    if not ok:
        raise ValueError(detail)


def check(folder, run):
    pid = int((folder / "qemu.pid").read_text(encoding="utf-8-sig"))
    host = (folder / "host.log").read_text(errors="replace")
    guest = (folder / "guest.serial").read_bytes().decode("ascii", errors="replace")
    tests = guest.split("USER_PROBE")[1:]
    probes = re.findall(r"^LAB ctx=(\d+) probe=vk-readback$", host, re.M)
    require(1 <= run <= len(tests) and len(tests) == len(probes), "guest/probe count mismatch")
    section = tests[run-1].split("D3D_PROBE")[0]
    require("Virtio-GPU Venus (AMD Radeon 780M Graphics) vendor=0x1002 device_id=0x15bf" in section,
            "guest didn't report the expected adapter")
    require("USER_RESULT=0" in section, "guest did not exit successfully")
    match = re.search(r"PASS words=262144 dispatches=(\d+) seconds=([\d.]+) final_seed=([0-9a-f]+)"
                      r" checksum=([0-9a-f]+)", section)
    require(match, "missing readback")
    count, seconds, seed, checksum = match.groups()
    require(int(count) > 0 and int(seed,16) == 0x750d5f81 + int(count) - 1, "seed mismatch")
    ctx = probes[run-1]
    cmds = [line for line in host.splitlines() if line.startswith("LAB ctx=" + ctx + " ")]
    for key in ("device=AMD Radeon 780M Graphics","vkCreateDevice result=0","vkGetDeviceQueue2",
                "vkCmdDispatch","vkQueueSubmit","completed_submits=" + count + " failed=0"):
        require(any(line.endswith(key) for line in cmds), "missing host evidence for " + key)
    with (folder / f"gpu-{run}.csv").open(encoding="utf-8-sig", newline="") as f:
        rows = list(csv.DictReader(f))
    require(rows and all(row["InstanceName"].startswith(f"pid_{pid}_") for row in rows),
            "GPU counter PID mismatch")
    active = [row for row in rows if "engtype_compute" in row["InstanceName"].lower()
              and 0 < float(row["Percent"]) <= 100]
    require(len({row["Timestamp"] for row in active}) >= 2, "missing compute activity")
    return dict(pid=pid, context=int(ctx), run=run, submits=int(count), seconds=float(seconds),
                verified_words=262144, final_seed=seed, checksum=checksum, compute=active)


def check_graphics(folder):
    """One clean boot, one draw-repeat, one sync test and one compute run."""
    compute = check(folder, 1)
    host = (folder / "host.log").read_text(errors="replace")
    guest = (folder / "guest.serial").read_bytes().decode("ascii", errors="replace")
    require("LAB reject" not in host and "WDDM unsupported" not in host, "rejected GPU command")
    require(guest.count("D3D_PROBE")==1 and guest.count("SYNC_PROBE")==1, "expected one run per probe")
    require(re.search(r"vgpu VirtIO GPU 3D \(WDDM\)[^\n]*\r?\nPNPDeviceID[^\n]*1AF4&DEV_1050[^\n]*\r?\n"
                      r"ConfigManagerErrorCode\s*:\s*0\s+Service\s*:\s*VioGpu3D", guest), "driver binding")
    sync = guest.split("SYNC_PROBE")[1].split("SYNC_RESULT=")
    require(len(sync)==2 and sync[1].startswith("0") and "API=1.3" in sync[0] and
            "SYNC2_PASS timeline=17 words=262144 value=780d1337" in sync[0], "sync2 readback")
    dx = guest.split("D3D_PROBE")[1].split("D3D_RESULT=")
    require(len(dx)==2 and dx[1].startswith("0"), "D3D failed")
    for key in ("vendor=1af4 device=1050 flags=0 hr=0x00000000",
                "D3D11CreateDevice hr=0x00000000 feature_level=0xb000",
                "draw pass=0 quadrants=4 pixels=65536 errors=0",
                "draw pass=1 quadrants=4 pixels=65536 errors=0", "texture readback hr=0x00000000"):
        require(key in dx[0], "missing guest evidence for " + key)
    match = re.search(r"D3D_PASS frames=(\d+) elapsed_ms=(\d+)",dx[0])
    require(match and int(match[2])>=16000 and int(match[1])>=2, "short draw test")
    frames = int(match[1])

    def trace(app):
        ids = re.findall(r"^LAB ctx=(\d+) app="+re.escape(app)+r"$",host,re.M)
        require(len(ids)==1, "ambiguous host context for "+app)
        lines = [line for line in host.splitlines() if line.startswith("LAB ctx="+ids[0]+" ")]
        for key in ("device=AMD Radeon 780M Graphics", "vkCreateDevice result=0", "failed=0"):
            require(any(line.endswith(key) for line in lines), "missing "+app+" "+key)
        return int(ids[0]),[line.split()[-1] for line in lines]

    sync_ctx, ops = trace("evq-sync2")
    require(ops.count("vkCmdPipelineBarrier2") and ops.count("vkQueueSubmit2")==2, "missing sync2 commands")
    draw_ctx, ops = trace("d3d.exe")
    for op in ("vkCmdDraw","vkCmdBeginRendering","vkCmdCopyImageToBuffer2"):
        require(ops.count(op)==frames, "draw count mismatch for "+op)
    require(ops.count("vkQueueSubmit2")>=frames and "vkCreateGraphicsPipelines" in ops, "graphics pipeline")
    with (folder / "draw-1.csv").open(encoding="utf-8-sig", newline="") as f:
        rows = list(csv.DictReader(f))
    require(rows and all(row["InstanceName"].startswith(f"pid_{compute['pid']}_") for row in rows),
            "3D counter PID mismatch")
    active = [row for row in rows if "engtype_3d" in row["InstanceName"].lower()
              and 0 < float(row["Percent"]) <= 100]
    require(len({row["Timestamp"] for row in active})>=2, "missing 3D samples")
    return dict(compute=compute, sync_context=sync_ctx, draw_context=draw_ctx,
                draws=frames, elapsed_ms=int(match[2]), pixels=frames*65536, engine_3d=active)


if __name__ == "__main__":
    folder = Path(sys.argv[1])
    mode = sys.argv[2] if len(sys.argv)>2 else "1"
    print(json.dumps(check_graphics(folder) if mode=="--graphics" else check(folder,int(mode)),indent=2))
