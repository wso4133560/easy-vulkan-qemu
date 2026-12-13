"""Stage a private Triton tree. Do not modify either upstream checkout."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

HERE = Path(__file__).resolve().parent
TRITON = Path("src/virtio/neptune/triton")


def check(root, expected):
    for name, digest in expected.items():
        path = root / name
        if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != digest:
            raise SystemExit(f"Source mismatch: {path}. See sources.json for the required revisions.")


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("mesa", type=Path)
    ap.add_argument("vgpu3d", type=Path)
    ap.add_argument("output", type=Path)
    args = ap.parse_args()
    manifest = json.loads((HERE / "sources.json").read_text())
    root = args.output
    root.mkdir(parents=True, exist_ok=False)
    # Quoted includes in the unmodified translation units must resolve to
    # the exact same patched triton.h as the AV1 DDI.
    for path in (args.mesa / TRITON).iterdir():
        if path.is_file() and path.suffix in (".c", ".h", ".inc"):
            (root / TRITON).mkdir(exist_ok=True, parents=True)
            shutil.copyfile(path, root / TRITON / path.name)
    for name in [*manifest["before"], "src/umd3d/vgpu_blt.h"]:
        src = args.vgpu3d if name.startswith("src/umd3d/") else args.mesa
        dst = root / name
        dst.parent.mkdir(exist_ok=True, parents=True)
        shutil.copyfile(src / name, dst)
    check(root, manifest["before"])
    subprocess.run(["patch", "-p1", "--fuzz=0", "--batch", "-i", str(HERE / "triton-ddi.patch")],
                   cwd=root, check=True)
    check(root, manifest["after"])


if __name__ == "__main__":
    main()
