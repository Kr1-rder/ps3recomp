#!/usr/bin/env python3
"""rA = 0 in a D-form load or store is the value 0, not GPR 0 (PowerISA V2.03
3.3.2, 4.6.2). The integer forms knew it; lfs/lfd/stfs/stfd, lwa and lmw/stmw
read r0.

Run: python tools/test_ppu_ra_zero.py
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ppu_disasm                                   # noqa: E402
from ppu_lifter import PPULifter, LiftedFunction    # noqa: E402

for op, ds in ((48, 0), (50, 0), (52, 0), (54, 0), (46, 0), (47, 0), (58, 2), (32, 0), (36, 0)):
    for ra in (0, 4):
        insn = ppu_disasm.decode((op << 26) | (30 << 21) | (ra << 16) | 0x100 | ds, 0x1000)
        c = PPULifter()._translate_op(insn, LiftedFunction(name="f", start_addr=0x1000, end_addr=0x2000))
        assert "0x100" in c or "256" in c, (insn.mnemonic, c)
        assert ("ctx->gpr[%d] +" % ra in c) == (ra != 0), (insn.mnemonic, c)
print("PASS: rA = 0 is the literal 0 in every D-form")
