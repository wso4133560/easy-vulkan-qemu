"""Stage the DXVK video bridge without changing DXVK or vgpu3d in place."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess

HERE = Path(__file__).resolve().parent


def check(root, files):
    for name, digest in files.items():
        path = root / name
        if (not path.is_file() or
                hashlib.sha256(path.read_bytes().replace(b"\r\n", b"\n")).hexdigest() != digest):
            raise SystemExit(f"Source mismatch at {path}. Check the revisions in sources.json.")


def check_revision(root, revision):
    # Allow unpacked source archives. For checkouts, also verify the commits.
    if (root / ".git").exists():
        actual = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=root, text=True).strip()
    elif (root / ".source-revision").is_file():
        actual = (root / ".source-revision").read_text().strip()
    else:
        return
    if actual != revision:
        raise SystemExit(f"{root} is at {actual}, need {revision}")


def apply(root, patch, *, upstream=False):
    # git apply in a nested ignored directory can silently skip every hunk.
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=str(root.parent))
    # Upstream context contains intentional spaces. Check every new line
    # in our patch independently, before validating the resulting digests.
    whitespace = "nowarn" if upstream else "error-all"
    subprocess.run(["git", "apply", f"--whitespace={whitespace}", "-"], cwd=root,
                   env=env, input=patch.read_bytes().replace(b"\r\n", b"\n"), check=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("dxvk", type=Path, help="clean recursive checkout, LF source files")
    ap.add_argument("vgpu3d", type=Path)
    ap.add_argument("output", type=Path, help="new directory outside the source trees")
    ap.add_argument("--video-profile", nargs=2, type=Path, metavar=("VS", "PS"),
                    help="optional local pair of vertex and pixel DXBC shaders")
    args = ap.parse_args()
    spec = json.loads((HERE / "sources.json").read_text())
    src, base, dst = (p.resolve() for p in (args.dxvk, args.vgpu3d, args.output))
    if dst.exists() or src in dst.parents or base in dst.parents:
        ap.error("choose a new output directory outside the source trees")
    check_revision(src, spec["dxvk"])
    check_revision(base, spec["vgpu3d"])
    check(base, {"patches/dxvk-vgpu.patch": spec["base_patch"]})
    for name, revision in spec["modules"].items():
        module = src / name
        if not module.is_dir() or not any(module.iterdir()):
            raise SystemExit(f"Missing submodule {module}. Use a recursive checkout.")
        check_revision(module, revision)
    shutil.copytree(src, dst, ignore=shutil.ignore_patterns(".git", "__pycache__"))
    apply(dst, base / "patches/dxvk-vgpu.patch", upstream=True)
    check(dst, spec["before"])
    apply(dst, HERE / "dxvk-video.patch")
    check(dst, spec["after"])
    check(dst, spec["library_before"])
    apply(dst, HERE / "dxvk-libraries.patch")
    check(dst, spec["library_after"])
    profile = dst / "src/d3d11/evq_local_profile.inc"
    if profile.exists():
        raise SystemExit("Unexpected shader profile in input tree")
    if args.video_profile:
        from video_profile import generate
        generate(*args.video_profile, profile)
    print(f"Verified {len(spec['after'])} video bridge files in {dst}")


if __name__ == "__main__":
    main()
