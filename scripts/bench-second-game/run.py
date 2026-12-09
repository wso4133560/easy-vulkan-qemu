"""Run one Quake II timedemo in the provisioned lab's private session directory."""
import argparse
import fcntl
import json
import os
import re
import socket
import subprocess
import time
from contextlib import ExitStack
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--lab", type=Path, required=True, help="JSON paths to provisioned lab tools")
parser.add_argument("backend", choices=("easy", "venus"))
parser.add_argument("mode", choices=("plain", "profile", "capture"))
parser.add_argument("tag")
args = parser.parse_args()
cfg = json.loads(args.lab.read_text())
backend, mode, tag = args.backend, args.mode, args.tag
if not re.fullmatch(r"[A-Za-z0-9_-]+", tag):
    parser.error("tag must contain only letters, digits, dashes and underscores")
session = Path(cfg["session"]).resolve()
session.mkdir(parents=True, exist_ok=True)
lock = (session / "run.lock").open("a")
fcntl.flock(lock.fileno(), fcntl.LOCK_EX | fcntl.LOCK_NB)
media = Path(cfg["media"]).resolve()
backend_cfg = cfg[backend]
qmp_script = Path(backend_cfg["qmp"])
serial = Path(backend_cfg["serial"])
width, height = 640, 480
easy = backend == "easy"

def qmp(command, **args):
    return json.loads(subprocess.check_output(["python3", qmp_script, command, json.dumps(args)]))

def media_device():
    drives = [d for d in qmp("query-block") if d.get("removable") and d.get("inserted")]
    device = backend_cfg.get("cd_device")
    if device:
        drives = [d for d in drives if d["device"] == device]
    if len(drives) != 1:
        raise RuntimeError("Set cd_device to the intended populated removable drive")
    return drives[0]

def revert(d, current, original):
    drive = next((item for item in qmp("query-block") if item["device"] == d), {})
    if drive.get("inserted", {}).get("file") == current:
        qmp("blockdev-change-medium", device=d, filename=original, format="raw")

def launch_guest():
    def key(code):
        qmp("human-monitor-command",**{"command-line":f"sendkey {code} 30"})
    key("meta_l-r")
    time.sleep(1)
    key("ctrl-a")
    time.sleep(.3)
    drive = backend_cfg.get("windows_cd_letter","D").lower()
    if len(drive)!=1 or drive not in "abcdefghijklmnopqrstuvwxyz": raise ValueError("invalid CD drive letter")
    mapping = {":":"shift-semicolon","\\":"backslash",".":"dot"}
    for char in drive+":\\play.cmd":
        key(mapping.get(char,char))
        time.sleep(.07)
    time.sleep(.4)
    key("ret")

def stop(proc):
    if proc.poll() is None:
        proc.terminate()
        proc.wait(timeout=10)

def logged_process(stack, path, cmd, env):
    log = stack.enter_context(path.open("wb"))
    proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT, env=env)
    stack.callback(stop, proc)
    return proc

env = dict(os.environ, DISPLAY=cfg["display"], XAUTHORITY=cfg["xauthority"])
subprocess.run(["xset","dpms","force","on"],env=env,check=True)
subprocess.run(["xset","s","reset"],env=env,check=True)
state = subprocess.check_output(["xset","q"],env=env,text=True)
if "Monitor is On" not in state:
    raise RuntimeError("host display asleep")
(session/f"{tag}.display").write_text(state)
guest_log = session / f"{tag}.guest"
if guest_log.exists():
    raise RuntimeError("tag already used")
with ExitStack() as stack:
    port = 0
    if easy:
        weston = Path(backend_cfg["weston_prefix"])
        libs = weston / "lib/x86_64-linux-gnu"
        mods = {"gl-renderer.so":libs/"libweston-9/gl-renderer.so", "x11-backend.so":libs/"libweston-9/x11-backend.so","kiosk-shell.so":libs/"weston/kiosk-shell.so"}
        runtime = session/"runtime"
        runtime.mkdir(mode=0o700,exist_ok=True)
        sock = runtime/"weston-x11"
        wenv = dict(env,XDG_RUNTIME_DIR=str(runtime),WESTON_DATA_DIR=str(weston/"share/weston"),LD_LIBRARY_PATH=f"{libs}:{libs}/weston",WESTON_MODULE_MAP=";".join(f"{k}={v}" for k,v in mods.items()))
        comp = logged_process(stack,session/f"{tag}.weston",[weston/"bin/weston",f"--backend={mods['x11-backend.so']}",f"--shell={mods['kiosk-shell.so']}","--no-config","--idle-time=0","--socket=weston-x11",f"--width={width}",f"--height={height}"],wenv)
        for _ in range(50):
            if sock.is_socket() and comp.poll() is None: break
            time.sleep(.1)
        if not sock.is_socket() or comp.poll() is not None: raise RuntimeError("compositor unavailable")
        with socket.socket() as s:
            s.bind(("127.0.0.1",0))
            port=s.getsockname()[1]
        shm=backend_cfg["ivshmem_file"]
        direct=backend_cfg["direct_socket"]
        renv=dict(env,WAYLAND_DISPLAY=str(sock),VK_REMOTING_IVSHMEM_FILE=shm,VK_REMOTING_DIRECT_SOCKET=str(direct),
                  VK_DRIVER_FILES=backend_cfg["host_icd"],VK_ICD_FILENAMES=backend_cfg["host_icd"],
                  VK_REMOTING_EXPERIMENTAL_COHERENT="1",VK_REMOTING_DIRECT_MAP="1",VK_REMOTING_COMMAND_RING="1",
                  VK_REMOTING_WAIT_COMPLETION="1",VK_REMOTING_READY_WAIT="1")
        if mode == "profile":
            renv.update(VK_REMOTING_INLINE_STATS="1",VK_REMOTING_FENCE_TIMINGS="1",
                        VK_REMOTING_ACQUIRE_STATS="1",VK_REMOTING_READY_WAIT_STATS="1")
        logged_process(stack,session/f"{tag}.renderer",[backend_cfg["renderer"],"--address","127.0.0.1","--port",str(port)],renv)
    d=media_device()
    original=d["inserted"]["file"]
    (session/f"{tag}.disc").write_text(original)
    iso=Path(backend_cfg.get("iso_build_directory", session)) / f"{session.name}-{tag}.iso"
    (media/"case.json").write_text(json.dumps(dict(backend=backend,mode=mode,width=width,height=height,tag=tag,port=port,session=session.name)))
    subprocess.run([cfg.get("genisoimage","genisoimage"),"-quiet","-J","-r","-V","Q2BENCH","-o",iso,media],check=True)
    target=str(Path(backend_cfg["iso_directory"]) / iso.name)
    offset=serial.stat().st_size
    qmp("blockdev-change-medium",device=d["device"],filename=target,format="raw")
    stack.callback(revert,d["device"],target,original)
    if "launch" in backend_cfg:
        subprocess.run(backend_cfg["launch"], cwd=backend_cfg["launch_cwd"], check=True)
    else:
        launch_guest()
    captured = False
    for _ in range(340):
        with serial.open("rb") as f:
            f.seek(offset)
            data=f.read()
        if easy and mode == "capture" and not captured and f"Q2 CAPTURE_READY {tag} 120,256".encode() in data:
            tree = subprocess.check_output(["xwininfo", "-root", "-tree"], env=env, text=True)
            windows = re.findall(r'^\s*(0x[0-9a-fA-F]+) "Weston Compositor - screen0"', tree, re.M)
            if len(windows) != 1:
                raise RuntimeError(f"Expected one lab Weston window, found {windows}")
            subprocess.run(["import", "-window", windows[0], session/f"{tag}.png"], env=env, check=True)
            captured = True
        if f"Q2 DONE {tag}\n".encode() in data.replace(b"\r",b"") or f"Q2 ERROR {tag} ".encode() in data: break
        time.sleep(1)
    guest_log.write_bytes(data)
    if easy and mode == "capture" and not captured:
        raise RuntimeError("Missing compositor capture at server frame 256")
    text=data.decode("utf-8",errors="replace")
    if f"Q2 DONE {tag}" not in text:
        raise RuntimeError(tag + " missing completion: " + "\n".join(x for x in text.splitlines() if not x.startswith("BLOB "))[-2500:])
    print(tag, re.findall(r"GAME ([1-9]\d{2} frames,.+ fps)", text), flush=True)
