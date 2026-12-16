#!/usr/bin/env python3
"""Build the opt-in x64 desktop producer without changing a normal UMD build."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
DXGI = "src/virtio/neptune/triton/tritonDxgi.c"
# Pre-gate DXGI digest -> (last patch in that recipe, final DXGI digest).
# The clean checkout applies only the DDI patch. The lab driver also applies
# private recycling changes before the desktop completion gate.
RECIPES = {
    "8a1e88479245908c0f3fe66e101189947d717fe40c24527fb42b61f7554033d5": (
        "triton-ddi.patch",
        "d1d8188c2d1207b1c80034c42d6a66d1298a19a18e9d0eb52e6a106c0271c142",
    ),
    "cc4985409a58e0cbdb3c320eda199ab228695cdac938db0a94036092025ddadc": (
        "recycle.patch",
        "ac8a3052236a3df3cfbe547159bc449663965c3211b49d4d4ffc2a487ac64460",
    ),
}


def stage(video, root):
    """Apply the additional hunk only after the pinned, private Triton patches."""
    dst = root / "guest/triton"
    shutil.copytree(video / "guest/triton", dst)
    for name in ("guest/venus", "include", "tests"):
        (root / name).symlink_to(video / name, target_is_directory=True)
    manifest = dst / "sources.json"
    files = json.loads(manifest.read_bytes())
    recipe = RECIPES.get(files["after"][DXGI])
    if recipe is None:
        raise ValueError("unverified Triton desktop producer")
    patch_name, expected = recipe
    if not (dst / patch_name).is_file():
        raise ValueError("missing Triton patch: " + patch_name)
    files["after"][DXGI] = expected
    # prepare.py verifies the original input and the final patched file.
    # Use the last patch in the private copy only, without touching the checkout.
    with (dst / patch_name).open("ab") as f:
        f.write(b"\n" + (HERE / "scanout-gate.patch").read_bytes())
    manifest.write_text(json.dumps(files, indent=2) + "\n")
    return dst, expected


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("paths", nargs=5, type=Path, metavar="PATH",
                     help="Mesa, vgpu3d, DDK, Vulkan include, new output directory")
    args = [p.resolve() for p in cli.parse_args().paths]
    if args[-1].exists():
        cli.error("use a new output directory")
    args[-1].parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args[-1].parent) as tmp:
        src, expected = stage(HERE.parents[2] / "video", Path(tmp))
        subprocess.run(["bash", str(src / "build-umd.sh"), *map(str, args)], check=True)
    if hashlib.sha256((args[-1] / "stage" / DXGI).read_bytes()).hexdigest() != expected:
        raise ValueError("scanout gate missing")


if __name__ == "__main__":
    main()
