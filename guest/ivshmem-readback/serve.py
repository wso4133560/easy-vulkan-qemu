"""One-client, one-run controller for the IVSHMEM diagnostic."""
import argparse
import hmac
from pathlib import Path
import secrets
import socket
import struct
import subprocess

parser = argparse.ArgumentParser(description=__doc__)
for name in ("worker", "shader", "shared_file"):
    parser.add_argument(name, type=Path)
args = parser.parse_args()
request = struct.Struct("<4sIII16s")
reply = struct.Struct("<4sIII")
payload_size = 1 << 20
token = secrets.token_bytes(16)

def read_exact(conn, size):
    data = bytearray()
    while len(data) < size:
        part = conn.recv(size - len(data))
        if not part:
            raise EOFError("guest disconnected")
        data.extend(part)
    return data

with socket.socket() as listener, args.shared_file.open("r+b", buffering=0) as shared:
    listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    listener.bind(("127.0.0.1", 24686))
    listener.listen(1)
    shared.write(token)
    print("listening 127.0.0.1:24686", flush=True)
    conn, _ = listener.accept()
    with conn:
        conn.settimeout(45)
        for seq in range(1, 9):
            magic, received_seq, mode, seed, received_token = request.unpack(read_exact(conn, request.size))
            if (magic != b"EVQ1" or seq != received_seq or mode not in (0, 1)
                    or not hmac.compare_digest(received_token, token)):
                raise ValueError("invalid request")
            job = subprocess.run([args.worker.resolve(), args.shader, "0", args.shared_file, str(seed)],
                                 timeout=30)
            conn.sendall(reply.pack(b"EVQ1", seq, job.returncode & 0xffffffff, seed))
            job.check_returncode()
            if mode:
                shared.seek(payload_size)
                bulk = shared.read(payload_size)
                if len(bulk) != payload_size:
                    raise EOFError("short backing file")
                conn.sendall(bulk)
            print(f"seq={seq} seed={seed:08x} req={request.size} reply={reply.size} "
                  f"socket_payload={payload_size if mode else 0}", flush=True)
        if read_exact(conn, 4) != b"DONE":
            raise ValueError("missing guest verification")
        # Kernel socket counters are an independent cross-check on Linux.
        print(subprocess.run(["ss", "-tin", "sport", "=", ":24686"], capture_output=True,
                             text=True, check=True).stdout, flush=True)
        print("guest confirmed all eight passes", flush=True)
