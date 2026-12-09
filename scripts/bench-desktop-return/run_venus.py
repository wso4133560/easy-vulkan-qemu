#!/usr/bin/env python3
"""Run the same Win32 HWND/desktop observer against the paired Venus guest."""
import argparse
import contextlib
import fcntl
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import time
from qmp_client import Qmp
from summarize import summarize


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("session",type=Path,help="paired Venus session with venus.serial")
    parser.add_argument("out",type=Path)
    parser.add_argument("tag")
    parser.add_argument("width",type=int)
    parser.add_argument("height",type=int)
    parser.add_argument("--rfb",action="store_true")
    parser.add_argument("--local-endpoints",action="store_true",help="QMP and VNC sockets are in the session directory")
    parser.add_argument("--serial",default="venus.serial", help="guest serial filename in session directory")
    parser.add_argument("--fast",action="store_true")
    args=parser.parse_args()
    if not re.fullmatch(r"[a-zA-Z0-9_-]+",args.tag):
        parser.error("invalid run tag")
    session=args.session.resolve()
    lock=(session/"bench.lock").open("a+")
    fcntl.flock(lock,fcntl.LOCK_EX | fcntl.LOCK_NB)
    root=session if args.local_endpoints else session.parent
    scripts=Path(__file__).resolve().parent
    out=(args.out/args.tag).resolve()
    out.mkdir(parents=True,exist_ok=False)
    media=out/"media"
    media.mkdir()
    build=scripts.parents[1]/"temp/desktop-meter/build"
    binary=build/("probe-fast.exe" if args.fast else "probe.exe")
    shutil.copy2(binary,media/"probe.exe")
    shutil.copy2(scripts/"measure.ps1",media)
    shutil.copy2(build/"display-mode.exe",media)
    (media/"run.cmd").write_bytes(b'@echo off\r\npowershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0measure.ps1"\r\n')
    (media/"case.json").write_text(json.dumps(dict(tag=args.tag,path="desktop",app="probe",backend="venus",width=args.width,height=args.height,rfb=args.rfb)))
    (out/"sha256.json").write_text(json.dumps({"probe.exe":hashlib.sha256((media/"probe.exe").read_bytes()).hexdigest()}))
    iso=session/(args.tag+".iso")
    if iso.exists(): raise FileExistsError(iso)
    subprocess.run(["genisoimage","-quiet","-J","-r","-o",iso,media],check=True)
    with Qmp(root/"control.sock") as q, contextlib.ExitStack() as stack:
        if args.rfb:
            fp=stack.enter_context((out/"observer.log").open("wb"))
            observer=subprocess.Popen(["python3","-B",scripts/"rfb-observe.py","--unix",root/"local.vnc","--point","32","32","--seconds","180","--input"],stdout=fp,stderr=subprocess.STDOUT)
            def stop_observer():
                if observer.poll() is None:
                    observer.terminate()
                    observer.wait(timeout=5)
            stack.callback(stop_observer)
        d=next(b for b in q.command("query-block") if b.get("removable") and b.get("inserted"))
        target=f"/work/{session.name}/{iso.name}"
        def mount(p):
            q.command("blockdev-change-medium",dict(device=d["device"],filename=p,format="raw"))
        mount(target)
        try:
            serial=session/args.serial; offset=serial.stat().st_size
            q.key("meta_l-r"); time.sleep(1.5); q.key("ctrl-a"); q.type_text("D:\\run.cmd"); time.sleep(.8); q.key("ret"); time.sleep(.6); q.key("ret")
            start=time.monotonic()
            while time.monotonic()-start<230:
                with serial.open("rb") as f: f.seek(offset); raw=f.read()
                text=raw.decode(errors="replace").replace("\r","")
                if text: (out/"guest.log").write_text(text)
                if "FAILED " in text: raise RuntimeError(text[-1000:])
                if "\nDONE" in text: break
                time.sleep(.3)
            else: raise RuntimeError("Venus probe timed out")
        finally:
            current=next(b for b in q.command("query-block") if b["device"]==d["device"])
            if current.get("inserted",{}).get("file")==target: mount(d["inserted"]["file"])
        if args.rfb:
            observer.wait(timeout=3)
    result=summarize(out/"guest.log",out/("observer.log" if args.rfb else "guest.log"))
    (out/"results.json").write_text(json.dumps(result,indent=2))
    print(json.dumps(result))


if __name__=="__main__":
    main()
