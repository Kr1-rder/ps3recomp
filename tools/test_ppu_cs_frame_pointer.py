#!/usr/bin/env python3
"""Callee-save pairing sees a slot written through a copied frame pointer.

`std rN,off(r1)` / `ld rN,off(r1)` is a callee-save pair only when nothing else
writes the slot. Stores through a register holding r1+off count too, but the
`mr` that copies such a register was never followed, and the offsets were
compared as text in two spellings (0xa8 against 0xA8), so any offset with a
letter in it never matched: the reload became the register's value at entry
and the stored value was lost.

Run: python tools/test_ppu_cs_frame_pointer.py
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ppu_disasm                       # noqa: E402
from ppu_lifter import PPULifter        # noqa: E402

BASE = 0x10000
BLR = 0x4E800020


def ld(rt, ra, d):    return (58 << 26) | (rt << 21) | (ra << 16) | (d & 0xFFFC)
def std(rs, ra, d):   return (62 << 26) | (rs << 21) | (ra << 16) | (d & 0xFFFC)
def addi(rt, ra, s):  return (14 << 26) | (rt << 21) | (ra << 16) | (s & 0xFFFF)
def mr(ra, rs):       return (31 << 26) | (rs << 21) | (ra << 16) | (rs << 11) | (444 << 1)


def body(*words):
    insns = [ppu_disasm.decode(w, BASE + 4 * i) for i, w in enumerate(words)]
    return "\n".join(PPULifter().lift_function(insns, BASE, BASE + 4 * len(words)).body_lines)


SNAP = "ctx->gpr[25] = _cs_25;"
for off in (0x70, 0xA8, -0x58):
    # a plain pair is still a callee-save
    b = body(std(25, 1, off), addi(25, 3, 1), ld(25, 1, off), BLR)
    assert SNAP in b, b
    # the slot is written again through r5 = r1+off-8, then through a copy of it
    for copy, ptr in (((), 5), ((mr(6, 5),), 6)):
        b = body(std(25, 1, off), addi(5, 1, off - 8), *copy, std(9, ptr, 8), ld(25, 1, off), BLR)
        assert SNAP not in b, b
print("PASS: a store through a frame pointer is not a callee-save")
