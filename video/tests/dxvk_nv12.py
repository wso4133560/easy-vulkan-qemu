"""Build and exercise the exact patched DXVK sampler on a Vulkan Video device."""
import argparse
from pathlib import Path
import re
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="patched DXVK tree")
    parser.add_argument("--include", type=Path, help="path containing vulkan/vulkan.h")
    parser.add_argument("--glslang", default="glslangValidator")
    parser.add_argument("--cxx", default="g++")
    parser.add_argument("--build-only", type=Path)
    args = parser.parse_args()
    src = args.source / "src" / "d3d11"
    with tempfile.TemporaryDirectory() as path:
        work = Path(path)
        api = sorted(set(re.findall(r"vk->(vk\w+)\(", (src / "evq_nv12.h").read_text())))
        (work / "dispatch.h").write_text(
            "".join(f"PFN_{fn} {fn} = ::{fn};\n" for fn in api))
        for name in ("d3d11_video_blit_vert.vert", "evq_nv12_frag.frag"):
            symbol = Path(name).stem
            subprocess.run([args.glslang, "-V", "--target-env", "vulkan1.3", src / "shaders" / name,
                            "--vn", symbol, "-o", work / (symbol + ".h")], check=True)
        binary = args.build_only or work / "nv12"
        includes = ["-I", args.include] if args.include else []
        subprocess.run([args.cxx, "-std=c++20", "-Wall", "-Werror", *includes, "-I", work,
                        "-I", src, Path(__file__).with_suffix(".cpp"), "-l:libvulkan.so.1",
                        "-o", binary], check=True)
        if not args.build_only:
            subprocess.run([binary], check=True)


if __name__ == "__main__":
    main()
