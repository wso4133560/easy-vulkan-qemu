"""Build the actual opt-in Venus burst policy with a deterministic clock."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("work", type=Path, help="staged source tree from prepare.py")
    args = ap.parse_args()
    path = "src/venus/vkr_ring.c"
    manifest = json.loads(Path(__file__).with_name("manifest.json").read_bytes())
    src = (args.work / "src/virgl" / path).read_bytes()
    if hashlib.sha256(src).hexdigest() != manifest["virgl"]["files"][path]:
        raise ValueError("staged ring source differs from manifest")
    text = src.decode("utf8")
    body = text[text.index("struct vkr_burst {"):text.index("static int\nvkr_ring_thread(")]
    main_test = """
int main(void)
{
   struct vkr_burst b = {0};
   assert(!vkr_burst_yield(&b, 0));
   vkr_burst_submit(&b, 1000);
   assert(!vkr_burst_yield(&b, 1100));
   vkr_burst_submit(&b, 2000);
   assert(!vkr_burst_yield(&b, 0));
   assert(!vkr_burst_yield(&b, 999));
   assert(vkr_burst_yield(&b, 81999));
   assert(!vkr_burst_yield(&b, 82000));
   vkr_burst_submit(&b, 90000);
   for (unsigned i=0; i<256; ++i) assert(vkr_burst_yield(&b, 90001));
   assert(!vkr_burst_yield(&b, 90001));
   vkr_burst_submit(&b, 90002);
   assert(!vkr_burst_yield(&b, 90003));
   vkr_burst_submit(&b, 1001000);
   assert(!vkr_burst_yield(&b, 1001001));
   vkr_burst_submit(&b, 1001002);
   assert(vkr_burst_yield(&b, 1001003));
   vkr_burst_submit(&b, 0);
   assert(!vkr_burst_yield(&b, 100));
   return 0;
}
"""
    with tempfile.TemporaryDirectory(dir=args.work) as tmp:
        c = Path(tmp, "burst.c")
        c.write_text("#include <assert.h>\n#include <stdint.h>\n#include <stdbool.h>\n"
                     + body + main_test, encoding="utf8")
        binary = Path(tmp, "check-burst")
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Werror", "-Wall",
                        "-Wextra", "-o", binary, c], check=True)
        subprocess.run([binary.resolve()], check=True)
    print("Verified warmup, time budget, yield limit, reset and clock failure")


if __name__ == "__main__":
    main()
