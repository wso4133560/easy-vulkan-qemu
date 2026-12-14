"""Build an optional local VS/PS profile. Never read shader files at runtime."""
import argparse
from hashlib import sha256
from pathlib import Path
import struct


def read_stage(path, vertex):
    size = path.stat().st_size
    if not 44 <= size <= 8192:
        raise ValueError(f"{path.name}: invalid shader size")
    data = path.read_bytes()

    def word(pos):
        if pos < 0 or pos + 4 > len(data):
            raise ValueError(f"{path.name}: missing shader word")
        return struct.unpack_from("<I", data, pos)[0]

    count = word(28)
    if (len(data) != size or data[:4] != b"DXBC" or word(20) != 1
            or word(24) != size or not 1 <= count <= 32):
        raise ValueError(f"{path.name}: invalid DXBC header")
    seen = set()
    spans = [(0, 32 + count * 4)]
    for i in range(count):
        pos = word(32 + i * 4)
        length = word(pos + 4)
        end = pos + 8 + length
        if (pos % 4 or end > size or any(pos < hi and end > lo for lo, hi in spans)):
            raise ValueError(f"{path.name}: invalid DXBC chunk")
        chunk = data[pos:pos + 4]
        if chunk not in (b"ISGN", b"OSGN", b"SHDR", b"SHEX") or chunk in seen:
            raise ValueError(f"{path.name}: unsupported DXBC chunk")
        spans.append((pos, end))
        seen.add(chunk)
        if chunk in (b"SHDR", b"SHEX"):
            version = word(pos + 8)
            if (length < 12 or word(pos + 12) * 4 != length or
                    version >> 16 != int(vertex) or version & 65535 not in (64, 65, 80)):
                raise ValueError(f"{path.name}: invalid stage or size")
    if len(seen) != 3 or not {b"ISGN", b"OSGN"}.issubset(seen):
        raise ValueError(f"{path.name}: need input, output and one shader")
    return data


def generate(vs, ps, destination):
    stages = [read_stage(vs, True), read_stage(ps, False)]
    lines = ["// Generated locally. Do not redistribute application shaders."]
    for name, data in zip(("vertexCode", "pixelCode"), stages):
        lines.append(f"alignas(4) inline constexpr unsigned char {name}[] = {{")
        for i in range(0, len(data), 16):
            lines.append("  " + "".join(f"0x{x:02x}," for x in data[i:i + 16]))
        lines.append("};")
        print(name, len(data), sha256(data).hexdigest())
    lines.extend(["inline constexpr VideoShader profile[] = {",
                  "  {vertexCode, sizeof(vertexCode), true},",
                  "  {pixelCode, sizeof(pixelCode), false},",
                  "};", "inline constexpr std::size_t profileCount = 2;"])
    destination.write_bytes(("\n".join(lines) + "\n").encode("ascii"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("vs", "ps", "destination"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    generate(args.vs, args.ps, args.destination)
