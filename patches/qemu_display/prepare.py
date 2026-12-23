#!/usr/bin/env python3
"""Create a private ui/ overlay for the pinned QEMU VNC build."""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
SOURCE = {
    "vnc.c": "491a8906ccffc3b39367ec30d35212f4dea011faab1a2ac4176978f7f0c51f0e",
    "vnc.h": "5382ac63e7a21ed9879079b0f41076b9c2d488d438060bd6d90af322f0bcf7fa",
}
OUTPUT = {
    "vnc.c": "8045ce613b23b58cf7a1a9f94ffb7003b113115fc121fd8aa8d2e3f5bbde46c5",
    "vnc.h": "a2b8c046b65b5b0ae3abe847e32d8452bcaec9dfe6fca25e800c1ca36c98176c",
    "evq_vnc.h": "9cd2cd60beed6437eb68cb0c14b3b057c8495fa5a75166b026c932194b4fa67d",
}


H264_OUTPUT = {
    "vnc.h": "3f36a60ac21415bc1fcd83ee685f531ae088ed30333871df5b0e2b229a05dabb",
    "vnc.c": "839769feaa2a7e0869b8c91c33c74d0b4237171a29eb4da1e0bd9ed266dc7af6",
}


FLOW_JOBS_SHA256 = "84806ac640a91af448febaf16ec6e6f687397e4bf8d73cbc16ca2f8f1cc2188c"
FLOW_OUTPUT = {
    "vnc.h": "35bcee93d0daa1006282427e775eeca3693e67ada53784d4ed90c5ef5a0aba39",
    "vnc.c": "3301d67e48b56448229b4ad4511a94e2046619b043619d2d6368b505b2faa30f",
    "vnc-jobs.c": "b2689713164b51b14aed9d5ba2c2d1069dac7a32784856399d9f06389177f711",
    "evq_flow.h": "3d9b92cc2497619e2bd9e057b9cd4c5b53cb3dc8d424023d12199dea066cc897",
    "evq_flow_rfb.inc": "8700125068d9e877263962b1aa25971827d8fee5d17c8651096e7927d47e2940"
}


FLOW_PLAIN = {
    **FLOW_OUTPUT,
    "vnc.c": "c07e907a61390ee1287b90f194e07f192520a5bc2124af866a472e018276c03e",
    "vnc.h": "218481c2988676a0e21675ad15973475d6b92e85665f3240b03ef82cdb5e7b02",
}


def join_before_renegotiation(path, h264):
    """Share the H.264 encoder barrier or add it to the plain VNC build."""
    source = path.read_text()
    if h264:
        old = "    if (vs->vd->evq_h264) {"
        new = "    if (vs->vd->evq_h264 || vs->vd->evq_flow) {"
    else:
        old = "    bool fence = false, continuous = false;"
        new = old + "\n\n    if (vs->vd->evq_flow) {\n        vnc_jobs_join(vs);\n    }"
    if source.count(old) != 1:
        raise SystemExit(f"Unexpected encoding negotiation in {path}")
    path.write_text(source.replace(old, new))


GL_EGL_SOURCE = "17075613bca48cef847eb060da032cdb75517c6068442546c075ca9bef4f31e4"
GL_OUTPUT = {
    "vnc.c": "216258dd1a6695fec2ed40a8818cf6946568dca550102b29463b5d11780cd81f",
    "vnc.h": "e875e2ea8d98e5e5c713d0523bc0490e6791be1b3c3f0fae1855b1ef3145d8b7",
    "evq_flow_rfb.inc": "721cac3a78383b5d27a02e114cd792a1bead80b67d2567386abda6186a9530cd",
    "evq_nvenc.c": "31fe0946da6681499fbb6e8e3c49dad0d4d7df1f96a38126a51ee456a15756e6",
    "evq_h264.h": "a54124f33e2ce5066be4617c0c4e07b64e6d3003cd52f608f63aaf0365e109ec",
    "egl-headless.c": "a84187e1374ffd9de55bbd017aa71c5d9c00091325ec60ebca91b0487d319df5",
    "evq_gl.h": "1992bcbbcc0cd8484e1c93fcfbe2d48655c0dd9b5c2c886991cd5047c6479d07",
    "evq_egl.inc": "0178c853b3c859ceb93dd38051315cd2932aad6a5cdb48ef50ddbdf12fa98063",
    "evq_vnc_gl.inc": "91c086bdfc9ef894a67e5d1a1c8144490ee770c88ba35ac0030b0cb88aafef47",
    "evq_async.inc": "74f14801499e10f6d6a4143151b585c08e0988daa60d0b2f3206194fb6c3477b",
}


UPLOAD_SOURCE = "f04ad18e42bf79f3b076050f7efacd3d18ab6bf4d406174a1ffdd710d3499180"
UPLOAD_OUTPUT = {
    "egl-headless.c": "3f299002114b39e06abc229c936aa0b4852840dc3c89d8eaa875e234ff5e1f5d",
    "evq_async.inc": "07254498b101fd596644987edfed085c9fc4976c1ce03e8510d8c8ac3f0207c5",
    "evq_egl.inc": "5df244b0fefc50585bf784759dcd1a65cccd9a825c200514fe97b032f7fc2473",
    "evq_gl.h": "b7c24542d62b9a962b5f09421aeb80a44e05137fb7626f6861b5ae3922a41b9b",
    "evq_upload.h": "2b380451a31bb542a93fbb8df958d37ca45bee7a9c9c5efc3a76cb1cd56a9a87",
    "evq_upload_gl.h": "5b3264bd63415c8717a29d73ac5735a3878afb527a4358cee9d92a04c2d619c6",
    "evq_vnc_gl.inc": "a1691167e58421f1ee629f17e4775ffcb5a5c6ef43dbb22d1638f3040794a54e",
    "virtio-gpu-virgl.c": "bf9e8c2b728cd75e433d62c1d285f3379bd9f3ab289108dcc3b62d537dc377b7",
    "vnc.c": "36dac9249981f8ef4ea80d01065554e1d178ee63a53be70b72bae1387513988e",
    "vnc.h": "7d8bef25a4a7bfaf4a810c132107ba5f0a981bee5664cc49f617b569900f1f38",
}


SCANOUT_OUTPUT = {
    "egl-headless.c": "484dedb5197edcafdf8f3e6594717a29a0ee7e38e1181a31435cac5340730e6c",
    "evq_egl.inc": "53c3522a303a255a6463614324259892caf9802e9a0712ac7434326ab294bd44",
    "evq_scanout.h": "0cbb60fd386050939814d157251f18b047af4d39898889de2cd25aedd4580037",
    "evq_upload.h": "f49cc9c0668467880530c42d8b0113265a50ef08d678166fd6c232bda146b652",
    "evq_vnc_gl.inc": "afeb6d25bcf958e4c0abb62841f56de226c2e235285a508881f2e05d8354289a",
    "virtio-gpu-virgl.c": "7fc42beb1957270f3beee2bfc5ab53e942dbb1f6db6a12e33ee485452af97d0f",
    "vnc.c": "86404d7a6e74aa024f2a8bb66a9bc98100d4fbca7c096f1c956c3f7fa3fc9038",
    "vnc.h": "f6bb2b53acfdd2767fe2dc8d83bcb8b4ae616efb8a7e92e6bf3b901bcad31ad5",
}


FIRST_GL_OUTPUT = {
    "egl-headless.c": "19e626580da32ac0e864a28d80c91fd86934273d8c60b2188ec3c263f5799b3a",
    "evq_egl.inc": "64ab6266eea6ec0537d5f677ed31dd32404b63f9b1661cd69076194d5aa92902",
    "evq_flow_rfb.inc": "067005ee957cc1d74a9120ee10139a48b4f66e0ef3392f882ac0c1b8678a2346",
    "evq_gl.h": "23ee602e4cab16832cbfab78481da671225dbe6bbb0312be158cbb91b45c8c96",
    "evq_vnc_gl.inc": "f17ade4fee64d17db117b7a333e86874a90e429e0701d40d8c20107053f537a6",
    "vnc.c": "99525a64c03b7e6886b9f02f8324a469b4c1d8f51142f01d0c55fb46ff007c68",
    "vnc.h": "60efdca9c697d3be33d71eb75b6360e6ab423923b2a80161d0d188b105d2d214",
}

SOURCE_QP_OUTPUT = {
    "evq_async.inc": "dd2c394ec00fc9cdbff617fbcf5221ee8e655c000a9a04033a62d5d3b8aca2aa",
    "evq_flow_rfb.inc": "0b035ebd67b6776e17b46ccdc626dbfe3f70efafd096a43e40ee76abea47cdb1",
    "evq_h264.h": "d47d898df1e57f0caa407e118b409d7454a5b9704de48887c00a3afb8bbce4a8",
    "evq_nvenc.c": "4837bb5eed70b59bebb59d8d7465b5805e9f6bdbdfb692491c47025b9a9c64b2",
    "evq_vnc_gl.inc": "9835a46ecddba395877c5476af05782af92821b21483017b7afa12f6b4398038",
    "vnc.h": "618820b2212e8cbe2e633649a24734362c64537271a075021cf4906b98fefd5a",
}


def check(path, expected):
    if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
        raise SystemExit(f"Unexpected SHA-256 for {path}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="unmodified QEMU 11.1.4 source")
    parser.add_argument("output", type=Path, help="new directory outside the source")
    parser.add_argument("--h264", action="store_true",
                        help="also prepare optional Linux RFB 50/NVENC support")
    parser.add_argument("--flow", action="store_true",
                        help="add optional bounded delivery for all RFB encodings")
    parser.add_argument("--gl-texture", action="store_true",
                        help="also prepare experimental egl-headless texture input for NVENC")
    parser.add_argument("--upload", action="store_true",
                        help="include the paired private VirtIO 2D upload module")
    parser.add_argument("--scanout", action="store_true",
                        help="build opt-in linear Windows desktop dma-buf import")
    parser.add_argument("--first-gl", action="store_true",
                        help="share one GL encoder across the first still and motion")
    parser.add_argument("--source-qp", action="store_true",
                        help="accept opt-in local encoder quality changes via Fence")
    args = parser.parse_args()
    if args.source_qp and not args.first_gl:
        parser.error("--source-qp requires --first-gl")
    if args.first_gl and not args.scanout:
        parser.error("--first-gl requires --scanout")
    if args.scanout and not args.upload:
        parser.error("--scanout requires --upload")
    if args.upload and not args.gl_texture:
        parser.error("--upload requires --gl-texture")
    if args.gl_texture and not (args.h264 and args.flow):
        parser.error("--gl-texture requires both --h264 and --flow")
    root = args.source.resolve()
    dest = args.output.absolute()
    if dest.exists() or dest.is_symlink():
        parser.error(f"{dest} already exists")
    if root in dest.resolve().parents:
        parser.error("output must be outside the source")
    if (root / "VERSION").read_text().strip() != "11.1.4":
        parser.error("Unexpected QEMU version")
    dest.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=dest.parent, prefix=".vnc-") as tmp:
        ui = Path(tmp) / "ui"
        ui.mkdir()
        for name, digest in SOURCE.items():
            shutil.copyfile(root / "ui" / name, ui / name)
            check(ui / name, digest)
        shutil.copyfile(HERE / "evq_vnc.h", ui / "evq_vnc.h")
        subprocess.run(["patch", "--batch", "--forward", "--fuzz=0", "-p1"],
                       cwd=tmp, input=(HERE / "vnc-pacing.patch").read_bytes(), check=True)
        for name, digest in OUTPUT.items():
            check(ui / name, digest)
        names = set(OUTPUT)
        if args.h264:
            codec = HERE / "h264"
            subprocess.run(["patch", "--batch", "--forward", "--fuzz=0", "-p1"],
                           cwd=tmp, input=(codec / "vnc-h264.patch").read_bytes(), check=True)
            for name, digest in H264_OUTPUT.items():
                check(ui / name, digest)
            for name in ("evq_h264.h", "evq_nvenc.c"):
                shutil.copyfile(codec / name, ui / name)
                names.add(name)
        if args.flow:
            shutil.copyfile(root / "ui/vnc-jobs.c", ui / "vnc-jobs.c")
            check(ui / "vnc-jobs.c", FLOW_JOBS_SHA256)
            subprocess.run(["patch", "--batch", "--forward", "--no-backup-if-mismatch",
                            "--fuzz=0", "-p1"],
                           cwd=tmp, input=(HERE / "vnc-flow.patch").read_bytes(), check=True)
            join_before_renegotiation(ui / "vnc.c", args.h264)
            for name in ("evq_flow.h", "evq_flow_rfb.inc"):
                shutil.copyfile(HERE / name, ui / name)
            for name, digest in (FLOW_OUTPUT if args.h264 else FLOW_PLAIN).items():
                check(ui / name, digest)
                names.add(name)
        if args.gl_texture:
            gl = HERE / "gl"
            shutil.copyfile(root / "ui/egl-headless.c", ui / "egl-headless.c")
            check(ui / "egl-headless.c", GL_EGL_SOURCE)
            for name in ("evq_gl.h", "evq_egl.inc", "evq_vnc_gl.inc", "evq_async.inc"):
                shutil.copyfile(gl / name, ui / name)
            subprocess.run(["patch", "--batch", "--forward", "--no-backup-if-mismatch",
                            "--fuzz=0", "-p1"],
                           cwd=tmp, input=(gl / "texture.patch").read_bytes(), check=True)
            subprocess.run(["patch", "--batch", "--forward", "--no-backup-if-mismatch",
                            "--fuzz=0", "-p1"],
                           cwd=tmp, input=(gl / "async.patch").read_bytes(), check=True)
            subprocess.run(["patch", "--batch", "--forward", "--no-backup-if-mismatch",
                            "--fuzz=0", "-p1"],
                           cwd=tmp, input=(gl / "double.patch").read_bytes(), check=True)
            subprocess.run(["patch", "--batch", "--forward", "--no-backup-if-mismatch",
                            "--fuzz=0", "-p1"],
                           cwd=tmp, input=(gl / "submit.patch").read_bytes(), check=True)
            for name, digest in GL_OUTPUT.items():
                check(ui / name, digest)
                names.add(name)
        if args.upload:
            gpu = "virtio-gpu-virgl.c"
            shutil.copyfile(root / "hw/display" / gpu, ui / gpu)
            check(ui / gpu, UPLOAD_SOURCE)
            for name in ("evq_upload.h", "evq_upload_gl.h"):
                shutil.copyfile(gl / name, ui / name)
            subprocess.run(["patch", "--batch", "--forward", "--no-backup-if-mismatch",
                            "--fuzz=0", "-p1"],
                           cwd=tmp, input=(gl / "upload.patch").read_bytes(), check=True)
            for name, digest in {**GL_OUTPUT, **UPLOAD_OUTPUT}.items():
                check(ui / name, digest)
                names.add(name)
        if args.scanout:
            shutil.copyfile(gl / "evq_scanout.h", ui / "evq_scanout.h")
            subprocess.run(["patch", "--batch", "--forward", "--no-backup-if-mismatch",
                            "--fuzz=0", "-p1"],
                           cwd=tmp, input=(gl / "scanout.patch").read_bytes(), check=True)
            for name, digest in {**GL_OUTPUT, **UPLOAD_OUTPUT, **SCANOUT_OUTPUT}.items():
                check(ui / name, digest)
                names.add(name)
        if args.first_gl:
            subprocess.run(["patch", "--batch", "--forward", "--no-backup-if-mismatch",
                            "--fuzz=0", "-p1"],
                           cwd=tmp, input=(gl / "first-frame.patch").read_bytes(), check=True)
            verified = {**GL_OUTPUT, **UPLOAD_OUTPUT, **SCANOUT_OUTPUT, **FIRST_GL_OUTPUT}
            for name, digest in verified.items():
                check(ui / name, digest)
        if args.source_qp:
            subprocess.run(["patch", "--batch", "--forward", "--no-backup-if-mismatch",
                            "--fuzz=0", "-p1"],
                           cwd=tmp, input=(gl / "source-qp.patch").read_bytes(), check=True)
            for name, digest in SOURCE_QP_OUTPUT.items():
                check(ui / name, digest)
        if set(p.name for p in ui.iterdir()) != names:
            parser.error("Unexpected files after applying patch")
        ui.rename(dest)
    print(f"Verified {len(names)} files under {dest}")


if __name__ == "__main__":
    main()
