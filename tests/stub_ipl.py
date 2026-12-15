#!/usr/bin/env python3
# A stand-in Saturn BIOS (IPL ROM, 512 KiB) for runs without the real one (CI: the BIOS is copyrighted and not in the
# repository). It runs no BIOS code: the master SH-2 writes a red back-screen colour into VDP2 VRAM, turns the display
# on (TVMD DISP) and loops. Enough for a run of the core through a renderer (frames of one colour, every frame drawn by
# VDP2); not a test of the BIOS or of the emulation.
#
#   python3 tests/stub_ipl.py <output file>
#
# Never written over a file, nor anywhere under tests/fixtures, where real BIOS dumps live (under the names the core
# looks for, which the stand-in takes too): it exits 1 instead. tests/test_stub_ipl.sh checks this.
#
# Every vector points at the program: the core resets the CPUs before it loads the IPL, so the master SH-2 starts at
# PC 0 and reaches it through an exception vector (an illegal instruction in the vector table).

import os
import struct
import sys
from pathlib import Path

IPL_SIZE = 512 * 1024
ENTRY = 0x20000400  # cache-through address of the program at ROM offset 0x400
STACK = 0x06004000  # work RAM high

# SH-2 code at 0x400, big-endian; mov.l @(disp,PC),Rn loads from (PC & ~3) + 4 + disp * 4
PROGRAM = [
    0xD103,  # 400 mov.l @(0x410),r1  VDP2 VRAM (the back screen table: BKTA 0)
    0xD004,  # 402 mov.l @(0x414),r0  RGB555 red
    0x2101,  # 404 mov.w r0,@r1
    0xD104,  # 406 mov.l @(0x418),r1  VDP2 TVMD
    0xD004,  # 408 mov.l @(0x41C),r0  DISP on, 320x224
    0x2101,  # 40A mov.w r0,@r1
    0xAFFE,  # 40C bra $
    0x0009,  # 40E nop
]
LITERALS = [0x25E00000, 0x0000001F, 0x25F80000, 0x00008000]  # at 0x410


def build() -> bytes:
    rom = bytearray(IPL_SIZE)
    for offset in range(0, 0x100, 4):
        struct.pack_into(">I", rom, offset, ENTRY)
    struct.pack_into(">I", rom, 0x04, STACK)  # power-on reset SP
    struct.pack_into(">I", rom, 0x0C, STACK)  # manual reset SP
    struct.pack_into(f">{len(PROGRAM)}H", rom, 0x400, *PROGRAM)
    struct.pack_into(f">{len(LITERALS)}I", rom, 0x410, *LITERALS)
    return bytes(rom)


def under_fixtures(path: Path) -> bool:
    # The path or one of its directories is tests/fixtures: compared as files (samefile), so links, ".." and another
    # letter case on a case-insensitive file system still match
    fixtures = Path(__file__).resolve().parent / "fixtures"
    target = path.resolve()
    for candidate in (target, *target.parents):
        try:
            if candidate.exists() and os.path.samefile(candidate, fixtures):
                return True
        except OSError:
            pass
    return False


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: stub_ipl.py <output file>")
    out = Path(sys.argv[1])
    if under_fixtures(out):
        sys.exit(f"stub_ipl.py: refusing {out}: it is under tests/fixtures, where real BIOS dumps live")
    try:
        with open(out, "xb") as f:
            f.write(build())
    except FileExistsError:
        sys.exit(f"stub_ipl.py: refusing {out}: the file exists (it may be a real BIOS dump)")
