#!/usr/bin/env python3
"""CR set-then-test fusion keeps a compare that something else still reads.

`fcmpu cr7; bso cr7,L; beq cr7,L` fused the first branch with the compare and
dropped the write of cr7, because the scan for other readers looked only for
the text `>> 0` and the beq tests bit 1: the beq then ran on an older compare.

Run: python tools/test_ppu_cr_fusion.py
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ppu_disasm                                   # noqa: E402
from ppu_lifter import PPULifter, _fuse_cr          # noqa: E402

BASE = 0x10000
BLR = 0x4E800020


def fcmpu(cr, a, b):  return (63 << 26) | (cr << 23) | (a << 16) | (b << 11)
def bc(bo, bi, d):    return (16 << 26) | (bo << 21) | (bi << 16) | (d & 0xFFFC)
def li(rt, i):        return (14 << 26) | (rt << 21) | i
def mfcr(rt):         return (31 << 26) | (rt << 21) | (19 << 1)


def fused(*words):
    insns = [ppu_disasm.decode(w, BASE + 4 * i) for i, w in enumerate(words)]
    func = PPULifter().lift_function(insns, BASE, BASE + 4 * len(words))
    return "\n".join(_fuse_cr(func.body_lines))


SO7, EQ7, EQ6 = 31, 30, 26
# nothing else reads cr7: still fused
b = fused(fcmpu(7, 1, 2), bc(12, SO7, 12), li(3, 1), BLR, li(3, 2), BLR)
assert "CR fusion" in b and "cr_val" not in b, b
# another field's bit is not a read of cr7
b = fused(fcmpu(7, 1, 2), bc(12, SO7, 12), bc(12, EQ6, 8), li(3, 1), li(3, 2), BLR)
assert "CR fusion" in b, b
# another bit of cr7, before the target and after it, and an mfcr
for words in ((fcmpu(7, 1, 2), bc(12, SO7, 16), bc(12, EQ7, 12), li(3, 1), BLR, li(3, 2), BLR),
              (fcmpu(7, 1, 2), bc(12, SO7, 8), li(3, 1), bc(12, EQ7, 8), li(3, 2), BLR),
              (fcmpu(7, 1, 2), bc(12, SO7, 8), li(3, 1), mfcr(4), BLR)):
    b = fused(*words)
    assert "CR fusion" not in b and "cr_val" in b, b
print("PASS: a compare with another reader keeps its CR write")
