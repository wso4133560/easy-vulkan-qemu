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


CLOCK_OUTPUT = {
    "ac8a3052236a3df3cfbe547159bc449663965c3211b49d4d4ffc2a487ac64460":
        "b8eee0988a8c72bb3cb4edabac54681321143c964231d1cae7aa591962f268b1",
    "d1d8188c2d1207b1c80034c42d6a66d1298a19a18e9d0eb52e6a106c0271c142":
        "ef76025315465849a72def1ac6d920c95e096831857da8eaf0c6e090eb7e7388",
}


def stage(video, root, present_clock=False):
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
        if present_clock:
            f.write(b"\n" + (HERE / "present-clock.patch").read_bytes())
            shutil.copyfile(HERE / "evq_present_clock.h", dst / "evq_present_clock.h")
            files["after"][DXGI] = expected = CLOCK_OUTPUT[expected]
    manifest.write_text(json.dumps(files, indent=2) + "\n")
    return dst, expected


def enable_chain(src):
    """Use only the isolated copy after prepare.py verified the full pinned tree."""
    for name in ("evq_window_chain.h", "evq_window_chain.inc", "instrument_window.py"):
        shutil.copyfile(HERE / name, src / name)
    build = src / "build-umd.sh"
    script = build.read_text()
    entry = 'python3 "$HERE/prepare.py" "$MESA" "$VGPU" "$OUT/stage"'
    if script.count(entry) != 1:
        raise ValueError("unexpected Triton build layout")
    build.write_text(script.replace(entry, entry + '\npython3 -B "$HERE/instrument_window.py" "$OUT/stage"'))
    clock = src / "evq_present_clock.h"
    clock.write_text("#define EVQ_WINDOW_CHAIN 1\n" + clock.read_text())


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--present-clock", action="store_true",
                     help="include opt-in DWM primary timing events in a lab UMD")
    cli.add_argument("--window-chain", action="store_true",
                     help="trace Edge and DWM resource identities in the private timing build")
    cli.add_argument("paths", nargs=5, type=Path, metavar="PATH",
                     help="Mesa, vgpu3d, DDK, Vulkan include, new output directory")
    options = cli.parse_args()
    args = [p.resolve() for p in options.paths]
    if args[-1].exists():
        cli.error("use a new output directory")
    args[-1].parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args[-1].parent) as tmp:
        src, expected = stage(HERE.parents[2] / "video", Path(tmp), options.present_clock or options.window_chain)
        if options.window_chain:
            enable_chain(src)
        subprocess.run(["bash", str(src / "build-umd.sh"), *map(str, args)], check=True)
    if options.window_chain:
        root = args[-1] / "stage"
        hashes = json.loads((root / "window-chain.json").read_bytes())
        if hashes[DXGI][0] != expected or len(hashes) != 5:
            raise ValueError("unexpected chain input")
        for name, (_, digest) in hashes.items():
            if hashlib.sha256((root / name).read_bytes()).hexdigest() != digest:
                raise ValueError("instrumented source changed: " + name)
        expected = hashes[DXGI][1]
    if hashlib.sha256((args[-1] / "stage" / DXGI).read_bytes()).hexdigest() != expected:
        raise ValueError("scanout gate missing")


if __name__ == "__main__":
    main()
