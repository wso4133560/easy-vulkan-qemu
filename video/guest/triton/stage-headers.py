"""Stage the headers required by the MinGW WDDM build, without modifying a checkout."""
import argparse
from pathlib import Path
import zipfile

SDK_PATH = "c/Include/10.0.26100.0/"
WDK = (
    "um/d3d10TokenizedProgramFormat.hpp", "um/d3d11TokenizedProgramFormat.hpp",
    "um/d3d12TokenizedProgramFormat.hpp", "um/d3d10umddi.h", "um/d3d12umddi.h",
    "shared/d3dkmddi.h", "um/d3dumddi.h",
)
SDK = (
    "um/dxgiddi.h", "um/dxmini.h",
    "shared/d3dkmdt.h", "shared/d3dkmthk.h", "shared/d3dukmdt.h",
)
MINGW = (
    "d3d11.h", "d3d11_1.h", "d3d11_2.h", "d3d11_3.h", "d3d11_4.h",
    "d3d12.h", "d3d12sdklayers.h", "d3d12shader.h", "d3dcommon.h", "dxva.h",
)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("sdk", type=Path, help="Microsoft.Windows.SDK.CPP 10.0.26100.6584 .nupkg")
    ap.add_argument("wdk", type=Path, help="Microsoft.Windows.WDK.x64 10.0.26100.6584 .nupkg")
    ap.add_argument("mingw", type=Path, help="mingw-w64-13.0.0/mingw-w64-headers/include")
    ap.add_argument("output", type=Path, help="fresh output directory")
    args = ap.parse_args()
    headers = {name: (args.mingw / name).read_bytes() for name in MINGW}
    for pkg, files in [(args.sdk, SDK), (args.wdk, WDK)]:
        with zipfile.ZipFile(pkg) as z:
            for name in files:
                headers[Path(name).name] = z.read(SDK_PATH + name)
    if b"DXVA_PicParams_AV1" not in headers["dxva.h"]:
        ap.error("Selected MinGW does not expose AV1")
    args.output.mkdir(parents=True, exist_ok=False)
    for name, data in headers.items():
        (args.output / name).write_bytes(data)
    print(f"Staged {len(headers)} headers in {args.output}")


if __name__ == "__main__":
    main()
