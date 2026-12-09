#!/usr/bin/env python3
"""Build a standalone crash-consistent qcow2 with a QEMU managed live backup."""
import json
import os
from pathlib import Path
import subprocess
import sys
import time
from qmp_client import Qmp


def backup(source_qmp, source_disk, destination):
    target=Path(destination).resolve()
    if target.exists():
        raise ValueError(f"expected a new backup target: {target}")
    # The verification VM accepts a single QMP connection. Release it between
    # job polls so a concurrent independent management request can complete.
    def command(name, args=None):
        with Qmp(source_qmp) as connection:
            return connection.command(name,args)
    block=next(b["inserted"] for b in command("query-block")
               if b.get("inserted",{}).get("file")==str(Path(source_disk).resolve()))
    source_node=block["node-name"]
    size=block["image"]["virtual-size"]
    subprocess.run(["qemu-img","create","-f","qcow2",target,str(size)],check=True)
    job="deskcopy"+str(os.getpid())
    node=job+"target"
    command("blockdev-add",{"node-name":node,"driver":"qcow2","file":{"driver":"file","filename":str(target)}})
    started=False
    try:
        command("blockdev-backup",{"job-id":job,"device":source_node,"target":node,
                                   "sync":"full","auto-dismiss":False})
        started=True
        while True:
            state=next(r for r in command("query-jobs") if r["id"]==job)
            if state["status"]=="concluded":
                command("job-dismiss",{"id":job})
                started=False
                if state.get("error"):
                    raise RuntimeError(state)
                break
            if state["status"]=="paused":
                raise RuntimeError(state)
            time.sleep(1)
    finally:
        if started:
            command("job-cancel",{"id":job})
            for _ in range(100):
                state=next((r for r in command("query-jobs") if r["id"]==job),{})
                if state.get("status")=="concluded":
                    command("job-dismiss",{"id":job}); break
                time.sleep(.1)
        command("blockdev-del",{"node-name":node})
    print(json.dumps({"backup":str(target),"source":source_node,"bytes":size,"standalone":True}))


if __name__=="__main__":
    backup(*sys.argv[1:])
