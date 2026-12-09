#!/usr/bin/env python3
"""Small QMP client used by the isolated measurement VM."""
import json
import socket
import sys
import time
from pathlib import Path


class Qmp:
    def __init__(self, path):
        self.sock = socket.socket(socket.AF_UNIX)
        self.sock.settimeout(20)
        self.sock.connect(str(path))
        self.fp = self.sock.makefile("rwb", buffering=0)
        self.events = []
        self.fp.readline()
        self.command("qmp_capabilities")

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc_value, traceback):
        self.fp.close()
        self.sock.close()

    def command(self, name, args=None):
        self.fp.write((json.dumps(dict(execute=name,arguments=args or {}))+"\n").encode())
        while True:
            msg = json.loads(self.fp.readline())
            if "error" in msg:
                raise RuntimeError(msg["error"])
            if "return" in msg:
                return msg["return"]
            self.events.append(msg)

    def key(self, keys):
        self.command("human-monitor-command", {"command-line":"sendkey "+keys+" 30"})
        time.sleep(.085)

    def type_text(self, text):
        mapping = {" ":"spc", "-":"minus", ".":"dot", ":":"shift-semicolon", "\\":"backslash", "/":"slash", "_":"shift-minus"}
        for c in text:
            key = mapping.get(c,c.lower())
            self.key("shift-"+key if c.isupper() else key)


if __name__ == "__main__":
    q = Qmp(sys.argv[1])
    cmd = sys.argv[2]
    if cmd=="run":
        q.key("meta_l-r")
        time.sleep(1.5)
        q.key("ctrl-a")
        q.type_text(sys.argv[3])
        q.key("ret")
    elif cmd=="login":
        q.key("ret")
        time.sleep(2)
        q.type_text(Path(sys.argv[3]).read_text().strip())
        q.key("ret")
    else:
        print(json.dumps(q.command(cmd,json.loads(sys.argv[3]) if len(sys.argv)>3 else None)))
