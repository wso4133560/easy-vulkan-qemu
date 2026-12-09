"""Run one vkQuake timedemo on a provisioned Windows VM. See README.md."""
import fcntl
import json
import os
import re
import signal
import socket
import subprocess
import sys
import time
from contextlib import ExitStack
from pathlib import Path

def interrupted(signum, _frame):
    raise SystemExit(128 + signum)

signal.signal(signal.SIGTERM, interrupted)
session = Path.cwd()
lab = json.loads(Path(os.environ.get("PAIR_LAB", "lab.json")).read_text())
backend, w, h, tag = sys.argv[1:]
width, height = int(w), int(h)
if backend not in ("easy", "venus") or width <= 0 or height <= 0 or not re.fullmatch(r"[\w-]+", tag):
    raise ValueError("expected easy|venus WIDTH HEIGHT unique-tag")
endpoint = lab[backend]
serial = Path(endpoint["serial"])
env = dict(os.environ, **lab.get("environment", {}))
lock = (session / "bench.lock").open("a+")
fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)

def qmp(command, **args):
    with socket.socket(socket.AF_UNIX) as sock:
        sock.settimeout(12)
        sock.connect(endpoint["qmp"])
        with sock.makefile("rwb", buffering=0) as channel:
            def request(name, arguments):
                channel.write((json.dumps({"execute":name,"arguments":arguments})+"\n").encode())
                while True:
                    result=json.loads(channel.readline())
                    if "return" in result: return result["return"]
                    if "error" in result: raise RuntimeError(result["error"])
            greeting=json.loads(channel.readline())
            if "QMP" not in greeting: raise RuntimeError("unexpected QMP greeting")
            request("qmp_capabilities",{})
            return request(command,args)

def cd():
    return next(d for d in qmp("query-block") if d["device"] == endpoint["cd_device"])

def restore(original, target):
    if cd().get("inserted",{}).get("file") == target:
        qmp("blockdev-change-medium",device=endpoint["cd_device"],filename=original,format="raw")
    if cd().get("inserted",{}).get("file") != original:
        raise RuntimeError("original optical medium was not restored")

def launch_guest():
    def key(code):
        qmp("human-monitor-command",**{"command-line":f"sendkey {code} 30"})
    key("meta_l-r")
    time.sleep(1)
    key("ctrl-a")
    time.sleep(.3)
    drive = endpoint.get("windows_cd_letter","D").lower()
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
        try: proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()

def start(stack, suffix, command, environment):
    log = stack.enter_context((session / f"{tag}.{suffix}").open("xb"))
    p = subprocess.Popen(command,stdout=log,stderr=subprocess.STDOUT,env=environment)
    stack.callback(stop,p)
    return p

def start_easy(stack):
    weston=lab["weston"]
    runtime=Path(weston.get("runtime_dir",session/"runtime"))
    runtime.mkdir(mode=0o700,exist_ok=True)
    sock=runtime/"weston-pair"
    cmd=[weston["binary"],*weston["arguments"],"--socket=weston-pair","--idle-time=0",f"--width={width}",f"--height={height}"]
    if [width,height] == lab["native_display"]: cmd.append("--fullscreen")
    comp_env=dict(env)
    comp_env.update(weston.get("environment",{}))
    comp_env["XDG_RUNTIME_DIR"]=str(runtime)
    comp=start(stack,"weston",cmd,comp_env)
    for _ in range(50):
        if comp.poll() is not None: raise RuntimeError("Weston exited before creating its socket")
        if sock.is_socket(): break
        time.sleep(.1)
    if not sock.is_socket(): raise RuntimeError("Weston socket unavailable")
    with socket.socket() as free:
        free.bind(("127.0.0.1",0))
        port=free.getsockname()[1]
    host_env=dict(env)
    host_env.update(lab["renderer"].get("environment",{}))
    host_env["WAYLAND_DISPLAY"]=str(sock)
    start(stack,"renderer",[lab["renderer"]["binary"],"--address","127.0.0.1","--port",str(port)],host_env)
    return port

def check_display():
    subprocess.run(["xset","dpms","force","on"],env=env,check=True)
    subprocess.run(["xset","s","reset"],env=env,check=True)
    state=subprocess.check_output(["xset","q"],env=env,text=True)
    if "Monitor is On" not in state: raise RuntimeError("host display asleep")
    (session/f"{tag}.display").write_text(state)

def main():
    media=session/"media"
    guest_log=session/f"{tag}.guest"
    iso=Path(endpoint["iso_host_dir"])/f"{session.name}-{tag}.iso"
    if iso.exists() or guest_log.exists(): raise FileExistsError(f"choose another tag: {tag}")
    check_display()
    with ExitStack() as stack:
        port=start_easy(stack) if backend=="easy" else 0
        original=cd()["inserted"]["file"]
        (session/f"{tag}.disc").write_text(original)
        (media/"case.json").write_text(json.dumps(dict(backend=backend,width=width,height=height,tag=tag,port=port,
                    session=session.name,host=endpoint.get("renderer_guest_host","10.0.2.2"))))
        subprocess.run(["genisoimage","-quiet","-J","-r","-V","PAIRED","-o",iso,media],check=True)
        target=str(Path(endpoint["iso_qemu_dir"])/iso.name)
        offset=serial.stat().st_size
        qmp("blockdev-change-medium",device=endpoint["cd_device"],filename=target,format="raw")
        stack.callback(restore,original,target)
        launch_guest()
        with serial.open("rb") as stream:
            stream.seek(offset)
            data=bytearray()
            for attempt in range(150):
                data.extend(stream.read())
                if b"PAIR DONE " in data or b"PAIR ERROR " in data: break
                if attempt == 12 and b"PAIR BEGIN " not in data:
                    qmp("human-monitor-command",**{"command-line":"sendkey ret 40"})
                time.sleep(1)
        guest_log.write_bytes(data)
        text=data.decode(errors="replace")
        if f"PAIR DONE {tag}" not in text or f"extent={width}x{height} " not in text or "recreated=0 failed=0" not in text:
            raise RuntimeError(f"incomplete run, see {guest_log}")
        result=re.search(r"^GAME (969 frames.+)",text,re.M)[1]
    if not lab.get("keep_iso",False):
        iso.unlink()
    print(tag,result,flush=True)

if __name__=="__main__":
    main()
