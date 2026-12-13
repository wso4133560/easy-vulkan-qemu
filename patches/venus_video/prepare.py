#!/usr/bin/env python3
"""Prepare the pinned Venus runtime. Run only in a separate working directory."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess

HERE = Path(__file__).resolve().parent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="runtime build directory containing src/")
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--fetch", action="store_true", help="fetch the pinned upstream revisions into new directories")
    action.add_argument("--apply", action="store_true", help="patch pristine staging copies under src/ in place")
    action.add_argument("--verify", action="store_true", help="verify already patched sources without changing them")
    parser.add_argument("--all", action="store_true", help="also include Linux Mesa and protocol development sources")
    args = parser.parse_args()
    src = args.output.resolve() / "src"
    manifest = json.loads((HERE / "manifest.json").read_text(encoding="utf-8"))
    groups = []
    for name, info in manifest.items():
        if name in ("proto", "mesa") and not args.all:
            continue
        tree = src / ("wmesa" if name == "windows" else name)
        patch = HERE / ("wddm-venus-video.patch" if name == "windows" else name + "-av1.patch")
        if args.fetch and tree.exists():
            parser.error(f"{tree} already exists")
        if not args.fetch and not tree.is_dir():
            parser.error(f"Missing {tree}")
        groups.append((tree, patch, info))

    if args.fetch:
        for tree, _, info in groups:
            tree.mkdir(parents=True)
            for argv in [["init", "-q"], ["fetch", "--depth=1", info["upstream"], info["commit"]],
                         ["checkout", "-q", "--detach", info["commit"]]]:
                subprocess.run(["git", *argv], cwd=tree, check=True)

    if not args.verify:
        for dry_run in [True, False]:
            for tree, patch, _ in groups:
                cmd = ["patch", "--batch", "--forward", "--fuzz=0", "-s", "-p1"]
                if dry_run:
                    cmd.append("--dry-run")
                with patch.open("rb") as data:
                    subprocess.run(cmd, cwd=tree, stdin=data, check=True)
    for tree, _, info in groups:
        for file, expected in info["files"].items():
            path = tree / file
            if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
                raise SystemExit(f"Patched file mismatch: {path}")
        print(f"{tree.name}: verified {len(info['files'])} files")


if __name__ == "__main__":
    main()
