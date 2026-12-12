"""Expose the MinGW AV1 DXVA ABI to the Linux replay process."""
import sys
from pathlib import Path

if len(sys.argv) not in (2, 3):
    sys.exit("usage: generate_dxva.py dxva.h [output.h]")
source = Path(sys.argv[1])
try:
    text = source.read_text(encoding="utf-8-sig")
    start = text.index('typedef struct _DXVA_PicEntry_AV1 {')
    end = text.index('typedef struct _DXVA_Status_AV1 {', start)
    av1 = text[start:end]
    if 'DXVA_PicParams_AV1' not in av1 or 'DXVA_Tile_AV1' not in av1:
        raise ValueError("incomplete AV1 declarations")
except (OSError, ValueError) as exc:
    sys.exit(f"Cannot read the required AV1 definitions from {source} ({exc}). "
             "Set -DMINGW_DXVA_HEADER=/path/to/mingw-w64-13/include/dxva.h")
if len(sys.argv) == 2:
    sys.exit(0)  # Configure-time check, without modifying the output file.
header = '''#pragma once
#include <stdint.h>
typedef uint32_t UINT;
typedef uint32_t UINT32;
typedef uint16_t UINT16;
typedef uint16_t USHORT;
typedef uint8_t UCHAR;
typedef int8_t CHAR;
typedef int16_t SHORT;
typedef int32_t INT;
#define __C89_NAMELESS
#define __C89_NAMELESSSTRUCTNAME
#define __C89_NAMELESSUNIONNAME
#pragma pack(push,1)
'''
Path(sys.argv[2]).write_text(header + av1 + '#pragma pack(pop)\n')
