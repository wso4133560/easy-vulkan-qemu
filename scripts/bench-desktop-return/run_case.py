#!/usr/bin/env python3
"""Run one isolated-guest measurement and collect the two actual output surfaces."""
import argparse
import contextlib
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess
import time
from qmp_client import Qmp
from summarize import summarize


def run(*args, **kwargs):
    return subprocess.run([str(v) for v in args],check=True,**kwargs)


def stop(p):
    if p.poll() is None:
        p.terminate()
        try: p.wait(timeout=5)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()


def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("state",type=Path)
    ap.add_argument("out",type=Path)
    ap.add_argument("tag")
    ap.add_argument("path",choices=["desktop","host"])
    ap.add_argument("app",choices=["probe","quake"])
    ap.add_argument("width",type=int)
    ap.add_argument("height",type=int)
    ap.add_argument("--rfb",action="store_true",help="sample the guest output via RFB and disable the guest GDI polling thread")
    ap.add_argument("--dll",type=Path,required=True)
    ap.add_argument("--server",type=Path,required=True)
    ap.add_argument("--fast",action="store_true",help="use precomputed command buffers and semaphore-only frame submission")
    args=ap.parse_args()
    scripts=Path(__file__).resolve().parent
    project=scripts.parents[1]
    if args.rfb and (args.path!="desktop" or args.app!="probe"):
        ap.error("--rfb requires desktop probe")
    if not re.fullmatch(r"[a-zA-Z0-9_-]+",args.tag):
        ap.error("tag must contain letters, digits, dashes or underscores")
    state=args.state.resolve()
    lock = (state/"measurement.lock").open("a+")
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    out=(args.out/args.tag).resolve()
    out.mkdir(parents=True,exist_ok=False)
    baseline=project/"temp/vgpu3d-hxD21l/roundtrip-73X8g9Kl"
    weston=project/"temp/transport-z2AOhzWa/quakeperf-adUOZ5LG/weston-pkgs/root/usr"
    build=project/"temp/desktop-meter/build"
    runtime=out/"runtime"
    runtime.mkdir(mode=0o700)
    media=out/"media"
    media.mkdir()
    (media/"icd").mkdir()
    shutil.copy2(args.dll,media/"icd/icd.dll")
    shutil.copy2(baseline/"media/ring2/icd.json",media/"icd/icd.json")
    shutil.copy2(scripts/"measure.ps1",media)
    binary=build/("probe-fast.exe" if args.fast else "probe.exe")
    shutil.copy2(binary,media/"probe.exe")
    shutil.copy2(build/"display-mode.exe",media)
    if args.app=="quake":
        shutil.copytree(baseline/"media/quake",media/"quake")
        shutil.copytree(baseline.parent/"pair-R9WMsHn6/media/layer",media/"layer")
    (media/"run.cmd").write_bytes(b'@echo off\r\npowershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0measure.ps1"\r\n')
    with socket.socket() as sock:
        sock.bind(("127.0.0.1",0))
        port=sock.getsockname()[1]
    (media/"case.json").write_text(json.dumps(dict(tag=args.tag,port=port,path=args.path,app=args.app,width=args.width,height=args.height,rfb=args.rfb)))
    iso=state/(args.tag+".iso")
    if iso.exists(): raise FileExistsError(iso)
    run("genisoimage","-quiet","-J","-r","-V","EVQDESK","-o",iso,media)
    lib=weston/"lib/x86_64-linux-gnu"
    env=os.environ|dict(DISPLAY=":1",XAUTHORITY=f"/run/user/{os.getuid()}/gdm/Xauthority",
       XDG_RUNTIME_DIR=str(runtime),WESTON_DATA_DIR=str(weston/"share/weston"),
       LD_LIBRARY_PATH=f"{lib}:{lib}/weston",WESTON_MODULE_MAP=f"gl-renderer.so={lib}/libweston-9/gl-renderer.so;x11-backend.so={lib}/libweston-9/x11-backend.so;kiosk-shell.so={lib}/weston/kiosk-shell.so")
    server_env=os.environ|dict(WAYLAND_DISPLAY=str(runtime/"meter"),
        VK_DRIVER_FILES="/usr/share/vulkan/icd.d/nvidia_icd.json",VK_ICD_FILENAMES="/usr/share/vulkan/icd.d/nvidia_icd.json",
        VK_REMOTING_IVSHMEM_FILE=str(state/"primary.bar"), VK_REMOTING_DIRECT_SOCKET=str(Path((state/"broker-path").read_text().strip())/"renderer.sock"),
        VK_REMOTING_EXPERIMENTAL_COHERENT="1",VK_REMOTING_COMMAND_RING="1",VK_REMOTING_DIRECT_MAP="1",VK_REMOTING_WAIT_COMPLETION="1",VK_REMOTING_READY_WAIT="1")
    q=Qmp(state/"control.sock")
    run("xset","dpms","force","on",env=env)
    run("xset","s","reset",env=env)
    display_state=subprocess.check_output(["xset","q"],env=env,text=True)
    if "Monitor is On" not in display_state:
        raise RuntimeError("X11 host monitor is asleep")
    (out/"display.log").write_text(display_state)
    manifest = {str(path):hashlib.sha256(path.read_bytes()).hexdigest() for path in
                (args.dll.resolve(),args.server.resolve(),binary,build/"host-observe")}
    (out/"sha256.json").write_text(json.dumps(manifest,indent=2))
    serial=state/"serial.log"
    offset=serial.stat().st_size
    with contextlib.ExitStack() as stack:
        def process(command,log,environment):
            fp=stack.enter_context(open(out/log,"wb"))
            p=subprocess.Popen(command,stdout=fp,stderr=subprocess.STDOUT,env=environment)
            stack.callback(stop,p)
            return p
        before_ids=set(re.findall(r'(0x[0-9a-f]+) "Weston Compositor - screen0',subprocess.check_output(["xwininfo","-root","-tree"],env=env,text=True)))
        west=process([weston/"bin/weston",f"--backend={lib}/libweston-9/x11-backend.so",f"--shell={lib}/weston/kiosk-shell.so","--socket=meter","--no-config","--idle-time=0",f"--width={args.width}",f"--height={args.height}",*(["--fullscreen"] if args.width==1920 else [])],"weston.log",env)
        for _ in range(100):
            windows=subprocess.check_output(["xwininfo","-root","-tree"],env=env,text=True)
            ids=set(re.findall(r'(0x[0-9a-f]+) "Weston Compositor - screen0',windows))-before_ids
            if len(ids)==1 and (runtime/"meter").is_socket(): break
            if west.poll() is not None: raise RuntimeError("Weston exited")
            time.sleep(.1)
        if len(ids)!=1: raise RuntimeError("could not identify new Weston X11 output")
        xid=ids.pop()
        renderer=process([args.server.resolve(),"--address","127.0.0.1","--port",str(port)],"renderer.log",server_env)
        if args.path=="host" and args.app=="probe":
            observer=process([build/"host-observe",xid],"observer.log",env)
        elif args.rfb:
            vnc=next(s for s in q.command("query-vnc-servers") if s.get("server"))
            addr=next(a for a in vnc["server"] if a.get("family")=="ipv4")
            observer=process(["python3","-B",scripts/"rfb-observe.py","--port",str(addr["service"]),"--point","32","32","--seconds","180","--input"],"observer.log",os.environ.copy())
        cd=next(b for b in q.command("query-block") if b["removable"] and "inserted" in b)
        def mount(image):
            q.command("blockdev-change-medium",dict(device=cd["device"],filename=image,format="raw"))
        mount(str(iso))
        def restore_media():
            slot=next(b for b in q.command("query-block") if b["device"]==cd["device"])
            if slot.get("inserted",{}).get("file")==str(iso):
                mount(cd["inserted"]["file"])
        stack.callback(restore_media)
        q.key("meta_l-r"); time.sleep(1.5); q.key("ctrl-a"); q.type_text("D:\\run.cmd"); time.sleep(.8); q.key("ret"); time.sleep(.6); q.key("ret")
        start=time.monotonic()
        started=None
        screenshots=0
        while time.monotonic()-start<230:
            with serial.open("rb") as f:
                f.seek(offset); raw=f.read()
            guest=raw.decode("utf-8",errors="replace").replace("\r","")
            if (out/"guest.log").exists() or guest:
                (out/"guest.log").write_text(guest)
            if "GAMEHWND " in guest and started is None:
                started=time.monotonic()
            # Capture real Windows scanout through QMP, and the host compositor
            # window separately. Preserve game frames across startup/timedemo.
            if args.app=="quake" and started and (time.monotonic()-started)>.8+screenshots*2 and screenshots<10:
                snap=state/f"{args.tag}-{screenshots}.ppm"
                q.command("screendump",{"filename":str(snap)})
                run("convert",snap,out/f"windows-{screenshots}.png")
                snap.unlink()
                run("import","-window",xid,out/f"host-{screenshots}.png",env=env)
                screenshots+=1
            if "FAILED " in guest: raise RuntimeError(guest[-1800:])
            if "\nDONE" in guest: break
            if renderer.poll() is not None: raise RuntimeError("renderer exited")
            time.sleep(.1)
        else: raise RuntimeError("guest run timed out")
        if args.app=="probe":
            if args.path=="host" or args.rfb:
                observer.wait(timeout=3)
            obs=out/("observer.log" if args.path=="host" or args.rfb else "guest.log")
            result=summarize(out/"guest.log",obs)
            (out/"results.json").write_text(json.dumps(result,indent=2))
            print(json.dumps(result))
        else:
            print("\n".join(line for line in guest.splitlines() if line.startswith(("GAMEHWND","GAMESWAP","TIMED","GAME Device"))))


if __name__=="__main__":
    main()
