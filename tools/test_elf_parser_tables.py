#!/usr/bin/env python3
"""elf_parser.py: an executable's import table that closes its segment is read.

The table's end is one past its last byte. When the table is the last thing in its segment that is an address of no
segment, and the parser gave up: gen_imports.py wrote no imports and said nothing. No game data is involved."""
import os
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import elf_parser  # noqa: E402

VA = 0x10000


def image(tail):
    """An ET_EXEC with one import of two functions, its table followed by tail bytes."""
    seg = bytearray(0x60)
    struct.pack_into(">8I", seg, 0, 0x20, elf_parser.PROC_PRX_PARAM_MAGIC, 0, 0, 0, 0, VA + 0x60, VA + 0x8C)
    seg[0x20:0x28] = b"cellFoo\0"
    struct.pack_into(">2I", seg, 0x30, 0x11111111, 0x22222222)
    struct.pack_into(">2I", seg, 0x40, VA + 0x100, VA + 0x120)
    entry = bytearray(0x2C)
    entry[0] = 0x2C
    struct.pack_into(">H", entry, 6, 2)
    struct.pack_into(">3I", entry, 16, VA + 0x20, VA + 0x30, VA + 0x40)
    seg += entry + bytes(tail)
    head = b"\x7fELF" + bytes([2, 2, 1]) + bytes(9)
    head += struct.pack(">HHIQQQIHHHHHH", 2, 21, 1, VA, 0x40, 0, 0, 0x40, 0x38, 2, 0, 0, 0)
    off = 0x100
    for kind, size in ((1, len(seg)), (elf_parser.PT_PROC_PRX_PARAM, 0x20)):
        head += struct.pack(">IIQQQQQQ", kind, 4, off, VA, VA, size, size, 4)
    return head.ljust(off, b"\0") + seg


for tail in (16, 0):
    fd, path = tempfile.mkstemp(suffix=".elf")
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(image(tail))
        elf = elf_parser.ELFFile(path)
        elf.load()
    finally:
        os.unlink(path)
    got = [(i.name_str, i.nids) for i in elf.imports]
    if got != [("cellFoo", [0x11111111, 0x22222222])]:
        sys.exit("FAIL with %d bytes after the table: %r" % (tail, got))
print("PASS: the import table is read, also at the very end of its segment")
