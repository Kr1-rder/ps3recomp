#!/usr/bin/env python3
"""PPU lifter conformance suite.

Tests the lifter's ACTUAL EMISSIONS (not a parallel implementation): each case
encodes a real instruction word, round-trips it through ppu_disasm.decode
(verifying the encoding), asks PPULifter for the C statement it would emit for
that instruction, and wraps all statements in a generated C driver that runs
them against edge-case register inputs and compares results with expectations
computed here in Python straight from the PowerISA definitions.

Why this exists: two multi-session silent-miscompile hunts (spu_disasm il
double sign-extension; cntlzw(0) = raw __builtin_clz UB that dropped every
SPURS-queue wakeup signal) were single-instruction semantics bugs that a suite
like this catches in milliseconds. Sweep the class, don't spot-fix.

Usage:
    py -3 tools\\test_ppu_lift.py            # generate + compile + run
    py -3 tools\\test_ppu_lift.py --emit     # just write the C file
The compile step needs cl on PATH (the script self-launches vcvars64 like
scratch\\dobuild2.bat when cl is absent).

Scope (tranche 1): integer ALU/rotate/shift/carry/compare classes -- the
proven silent-miscompile territory. Memory ops, FP, and VMX are follow-on
tranches (VMX semantics already have manual-verified handling; loads/stores
need a vm stub harness). A minimal vm stub now backs the FP D-form
load/store-with-update RA writeback cases below (CASES gained optional
in_mem/exp_mem/in_fpr/exp_fpr fields); it is self-contained on purpose and
can grow with later memory-op tranches.
"""

import argparse
import os
import random
import shutil
import struct
import subprocess
import sys

TOOLS = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(TOOLS)
sys.path.insert(0, TOOLS)

import ppu_disasm                    # noqa: E402
from ppu_lifter import (PPULifter, LiftedFunction,          # noqa: E402
                        FENCE_PREAMBLE, HEADER_PREAMBLE)

MASK64 = (1 << 64) - 1
MASK32 = (1 << 32) - 1

# ---------------------------------------------------------------------------
# Instruction encoders (big-endian words). Every encoded word is round-tripped
# through ppu_disasm.decode and the mnemonic checked, so an encoding mistake
# here is reported as ENCODING, never as a false lifter failure.
# ---------------------------------------------------------------------------

def xo_form(xo, rt, ra, rb, oe=0, rc=0):
    return (31 << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (oe << 10) | (xo << 1) | rc

def x_logic(xo, rs, ra, rb, rc=0):   # and/or/... rs sits in the rt slot
    return (31 << 26) | (rs << 21) | (ra << 16) | (rb << 11) | (xo << 1) | rc

def d_form(op, rt, ra, imm):
    return (op << 26) | (rt << 21) | (ra << 16) | (imm & 0xFFFF)

def m_form(op, rs, ra, sh, mb, me, rc=0):
    return (op << 26) | (rs << 21) | (ra << 16) | (sh << 11) | (mb << 6) | (me << 1) | rc

def md_form(xo3, rs, ra, sh, mbe, rc=0):   # rldicl/rldicr/rldic/rldimi
    return ((30 << 26) | (rs << 21) | (ra << 16) | ((sh & 31) << 11)
            | ((mbe & 31) << 6) | ((mbe >> 5) << 5) | (xo3 << 2) | ((sh >> 5) << 1) | rc)

def xs_sradi(rs, ra, sh, rc=0):
    return ((31 << 26) | (rs << 21) | (ra << 16) | ((sh & 31) << 11)
            | (413 << 2) | ((sh >> 5) << 1) | rc)

def cmp_form(xo, bf, l, ra, rb):
    return (31 << 26) | (bf << 23) | (l << 21) | (ra << 16) | (rb << 11) | (xo << 1)

def cmpi_form(op, bf, l, ra, imm):
    return (op << 26) | (bf << 23) | (l << 21) | (ra << 16) | (imm & 0xFFFF)

def vx_form(xo, vd, va, vb):
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | xo

def fp_x_form(xo, bt, rc=0):   # opcd-63 X-form FPSCR bit ops (mtfsb0/mtfsb1/mtfsfi); RA/RB unused
    return (63 << 26) | (bt << 21) | (xo << 1) | rc

def spr_form(xo, rt, spr_num):   # mfspr/mtspr; the 10-bit spr field is two 5-bit halves swapped
    spr_raw = ((spr_num & 0x1F) << 5) | ((spr_num >> 5) & 0x1F)
    return (31 << 26) | (rt << 21) | (spr_raw << 11) | (xo << 1)

def sync_form(lfield):   # sync/lwsync/ptesync differ only by the 2-bit L field (bits 9..10)
    return (31 << 26) | ((lfield & 3) << 21) | (598 << 1)

EIEIO_WORD = (31 << 26) | (854 << 1)
ISYNC_WORD = (19 << 26) | (150 << 1)

# ---------------------------------------------------------------------------
# PowerISA reference semantics (independent of the lifter). 64-bit registers;
# CA per the 64-bit operation (PowerISA v2.03, the manual in the repo root).
# ---------------------------------------------------------------------------

def s64(v): v &= MASK64; return v - (1 << 64) if v >> 63 else v
def s32(v): v &= MASK32; return v - (1 << 32) if v >> 31 else v
def sxw(v): return s32(v) & MASK64          # sign-extend low word to 64

def ref_add(a, b):        return (a + b) & MASK64, None
def ref_addc(a, b):       s = a + b; return s & MASK64, s >> 64
def ref_adde(a, b, ca):   s = a + b + ca; return s & MASK64, s >> 64
def ref_addme(a, ca):     s = a + MASK64 + ca; return s & MASK64, s >> 64
def ref_addze(a, ca):     s = a + ca; return s & MASK64, s >> 64
def ref_subf(a, b):       return (b - a) & MASK64, None
def ref_subfc(a, b):      s = ((~a) & MASK64) + b + 1; return s & MASK64, s >> 64
def ref_subfe(a, b, ca):  s = ((~a) & MASK64) + b + ca; return s & MASK64, s >> 64
def ref_subfme(a, ca):    s = ((~a) & MASK64) + MASK64 + ca; return s & MASK64, s >> 64
def ref_subfze(a, ca):    s = ((~a) & MASK64) + ca; return s & MASK64, s >> 64
def ref_neg(a):           return (-a) & MASK64, None
def ref_cntlzw(a):        w = a & MASK32; return (32 if w == 0 else 31 - w.bit_length() + 1), None
def ref_cntlzd(a):        return (64 if a == 0 else 64 - a.bit_length()), None
def ref_extsb(a):         v = a & 0xFF; return (v - 0x100 if v >> 7 else v) & MASK64, None
def ref_extsh(a):         v = a & 0xFFFF; return (v - 0x10000 if v >> 15 else v) & MASK64, None
def ref_extsw(a):         return sxw(a), None
def ref_mullw(a, b):      return (s32(a) * s32(b)) & MASK64, None
def ref_mulhw(a, b):      return ((s32(a) * s32(b)) >> 32) & MASK32, None   # low32 defined; high undefined -> mask32 compare
def ref_mulhwu(a, b):     return (((a & MASK32) * (b & MASK32)) >> 32) & MASK32, None
def ref_mulld(a, b):      return (s64(a) * s64(b)) & MASK64, None
def ref_mulhd(a, b):      return ((s64(a) * s64(b)) >> 64) & MASK64, None
def ref_mulhdu(a, b):     return ((a * b) >> 64) & MASK64, None
def ref_mulli(a, imm):    return (s64(a) * imm) & MASK64, None

def rotl32(v, n): v &= MASK32; n &= 31; return ((v << n) | (v >> (32 - n))) & MASK32 if n else v
def rotl64(v, n): v &= MASK64; n &= 63; return ((v << n) | (v >> (64 - n))) & MASK64 if n else v

def mask32(mb, me):
    if mb <= me:
        return (MASK32 >> mb) & (MASK32 << (31 - me)) & MASK32
    return ((MASK32 >> mb) | (MASK32 << (31 - me))) & MASK32

def mask64(mb, me):
    if mb <= me:
        m = MASK64 if mb == 0 else (MASK64 >> mb)
        return m & ((MASK64 << (63 - me)) & MASK64)
    return ((MASK64 >> mb) | ((MASK64 << (63 - me)) & MASK64)) & MASK64

def ref_rlwinm(a, sh, mb, me):   return rotl32(a, sh) & mask32(mb, me), None
def ref_rlwimi(ra, rs, sh, mb, me):
    m = mask32(mb, me)
    return ((rotl32(rs, sh) & m) | (ra & MASK32 & ~m)) & MASK32, None   # low32 compare
def ref_rldicl(a, sh, mb): return rotl64(a, sh) & mask64(mb, 63), None
def ref_rldicr(a, sh, me): return rotl64(a, sh) & mask64(0, me), None
def ref_rldimi(ra, rs, sh, mb):
    m = mask64(mb, 63 - sh)
    return ((rotl64(rs, sh) & m) | (ra & ~m)) & MASK64, None

def ref_slw(a, b):
    n = b & 0x3F
    return 0 if n & 0x20 else ((a & MASK32) << n) & MASK32, None
def ref_srw(a, b):
    n = b & 0x3F
    return 0 if n & 0x20 else (a & MASK32) >> n, None
def ref_sld(a, b):
    n = b & 0x7F
    return 0 if n & 0x40 else (a << n) & MASK64, None
def ref_srd(a, b):
    n = b & 0x7F
    return 0 if n & 0x40 else a >> n, None

def ref_srawi(a, sh):
    rs = s32(a)
    if sh == 0:
        return sxw(a), 0
    out = (a & MASK32) & ((1 << sh) - 1)
    return (rs >> sh) & MASK64, 1 if (rs < 0 and out) else 0
def ref_sraw(a, b):
    n = b & 0x3F
    rs = s32(a)
    if n == 0:
        return sxw(a), 0
    if n >= 32:
        return (rs >> 31) & MASK64, 1 if (rs < 0) else 0
    out = (a & MASK32) & ((1 << n) - 1)
    return (rs >> n) & MASK64, 1 if (rs < 0 and out) else 0
def ref_sradi(a, sh):
    rs = s64(a)
    if sh == 0:
        return a & MASK64, 0
    out = a & ((1 << sh) - 1)
    return (rs >> sh) & MASK64, 1 if (rs < 0 and out) else 0

def ref_logic(op, a, b):
    f = {"and": a & b, "or": a | b, "xor": a ^ b, "nand": ~(a & b),
         "nor": ~(a | b), "andc": a & ~b, "orc": a | ~b, "eqv": ~(a ^ b)}[op]
    return f & MASK64, None

def ref_addi(a, imm):  return (a + imm) & MASK64, None
def ref_addic(a, imm): s = a + (imm & MASK64); return s & MASK64, s >> 64
def ref_subfic(a, imm):
    s = ((~a) & MASK64) + (imm & MASK64) + 1
    return s & MASK64, s >> 64

def ref_divw(a, b):
    d, n = s32(a), s32(b)
    if n == 0 or (d == -(1 << 31) and n == -1):
        return None, None                        # UNDEFINED: assert no-crash only
    return (int(d / n) if (d < 0) != (n < 0) else d // n) & MASK32, None
def ref_divwu(a, b):
    d, n = a & MASK32, b & MASK32
    if n == 0:
        return None, None
    return (d // n) & MASK32, None
def ref_divd(a, b):
    d, n = s64(a), s64(b)
    if n == 0 or (d == -(1 << 63) and n == -1):
        return None, None
    q = abs(d) // abs(n)
    return (q if (d < 0) == (n < 0) else -q) & MASK64, None
def ref_divdu(a, b):
    if b == 0:
        return None, None
    return (a // b) & MASK64, None

# --- vupk*: AltiVec sign-extend unpacks. Element SELECTION (which half of
# the 16 input bytes feeds the op) follows the AltiVec PEM (6-172..6-176):
# high = storage bytes 0-7, low = storage bytes 8-15. ppu_lifter.py's vupk*
# handlers now route every multi-byte lane through the vrh/vsth (halfword
# source of vupkhsh/vupklsh) and vsth (halfword result of vupkhsb/vupklsb)
# big-endian accessors, matching every other multi-byte-lane VMX handler
# (ppu: vmx element wise ops read big endian lanes fix). These references
# therefore use '>' (true big-endian) struct formats to predict the lifter's
# corrected output -- this used to be '<' (host LE), which modeled the
# pre-fix byte-reversed behavior as "correct"; it wasn't, it was the same
# class of bug this change fixes everywhere else.
def ref_vupkhsh(vb16):
    halfs = struct.unpack(">4h", vb16[0:8])          # high 4 halfwords, big-endian
    return struct.pack(">4i", *halfs)
def ref_vupklsh(vb16):
    halfs = struct.unpack(">4h", vb16[8:16])         # low 4 halfwords, big-endian
    return struct.pack(">4i", *halfs)
def ref_vupkhsb(vb16):
    bytes8 = struct.unpack(">8b", vb16[0:8])         # high 8 bytes (byte lanes: order-agnostic)
    return struct.pack(">8h", *bytes8)
def ref_vupklsb(vb16):
    bytes8 = struct.unpack(">8b", vb16[8:16])        # low 8 bytes (byte lanes: order-agnostic)
    return struct.pack(">8h", *bytes8)

def cr_nibble_signed(a, b):
    if s64(a) < s64(b): return 8
    if s64(a) > s64(b): return 4
    return 2
def cr_nibble_signed32(a, b):
    if s32(a) < s32(b): return 8
    if s32(a) > s32(b): return 4
    return 2
def cr_nibble_unsigned(a, b, bits):
    m = (1 << bits) - 1
    if (a & m) < (b & m): return 8
    if (a & m) > (b & m): return 4
    return 2

# ---------------------------------------------------------------------------
# Test-case construction
# ---------------------------------------------------------------------------

E64 = [0, 1, 2, MASK64, 0x7FFFFFFFFFFFFFFF, 0x8000000000000000,
       0xFFFFFFFF, 0x80000000, 0x7FFFFFFF, 0x100000000,
       0x123456789ABCDEF0, 0xFEDCBA9876543210]
rng = random.Random(0x59414B5A)   # deterministic
E64 += [rng.getrandbits(64) for _ in range(4)]

CASES = []   # dicts: name, word, in_regs {idx:val}, in_ca, expects [(reg, val, mask)], exp_ca, exp_cr(nibble,pos), may_trap
             # in_mem/exp_mem {addr: bytes} and in_fpr {freg: raw64 bits} /
             # exp_fpr [(freg, raw64 bits)] back the FP update-form cases below
             # (ctx->fpr is a double[32]; bits are compared as the raw
             # IEEE-754 pattern via memcpy, not value).

def case(name, word, in_regs, expects, in_ca=None, exp_ca=None, exp_cr=None, may_trap=False,
         in_mem=None, exp_mem=None, in_fpr=None, exp_fpr=None):
    CASES.append(dict(name=name, word=word, in_regs=in_regs, expects=expects,
                      in_ca=in_ca, exp_ca=exp_ca, exp_cr=exp_cr, may_trap=may_trap,
                      in_mem=in_mem or {}, exp_mem=exp_mem or {},
                      in_fpr=in_fpr or {}, exp_fpr=exp_fpr or []))

# VMX/vector cases: unlike the GPR CASES above, a vupk-family op reads/writes
# ctx->vr[] directly (no memory load/store instructions needed to exercise
# it), so a case here just seeds one input vector register's 16 raw bytes
# and checks one output vector register's 16 raw bytes. The byte contents
# are opaque here (chosen only to span sign/lane patterns); the ref_vupk*
# functions above are what predict the lifter's actual output for a given
# input, including its big-endian element read/write convention.
#
# va_reg/va_bytes and vc_reg/vc_bytes are optional: the original harness only
# covered unary vupk* (one input, vB); binary ops (vcmpgtsw, vadduwm, ...)
# also seed vA, and the VA-form vmaddfp also seeds vC. Kept at the end of the
# signature so the existing unary vcase(...) call sites above are untouched.
VCASES = []   # dicts: name, word, vb_reg, vb_bytes, vd_reg, exp_bytes, va_reg, va_bytes, vc_reg, vc_bytes

def vcase(name, word, vb_reg, vb_bytes, vd_reg, exp_bytes,
          va_reg=None, va_bytes=None, vc_reg=None, vc_bytes=None):
    VCASES.append(dict(name=name, word=word, vb_reg=vb_reg, vb_bytes=vb_bytes,
                       vd_reg=vd_reg, exp_bytes=exp_bytes,
                       va_reg=va_reg, va_bytes=va_bytes,
                       vc_reg=vc_reg, vc_bytes=vc_bytes))

def be_w(vals):    # N x uint32 (big-endian lane values) -> 4N raw bytes
    return struct.pack(f">{len(vals)}I", *(v & 0xFFFFFFFF for v in vals))
def be_h(vals):    # N x uint16 (big-endian lane values) -> 2N raw bytes
    return struct.pack(f">{len(vals)}H", *(v & 0xFFFF for v in vals))
def be_f(vals):    # N x float (big-endian lane values) -> 4N raw bytes
    return struct.pack(f">{len(vals)}f", *vals)

def va_form(xo6, vd, va, vb, vc):   # VA-form (vmaddfp/vnmsubfp/vsel/vperm/vsldoi/...)
    return (4 << 26) | (vd << 21) | (va << 16) | (vb << 11) | (vc << 6) | xo6

def pairs(n=6):
    ps = []
    for i in range(n):
        ps.append((E64[i * 3 % len(E64)], E64[(i * 5 + 2) % len(E64)]))
    ps += [(0, 0), (MASK64, 1), (0x7FFFFFFFFFFFFFFF, 1), (0x8000000000000000, MASK64),
           (0xFFFFFFFF, 1), (0x80000000, 0x80000000)]
    return ps

def build_cases():
    R = 3, 4, 5   # rt, ra, rb

    # --- XO-form arithmetic + carry family -------------------------------
    xo_ops = [
        ("add",    266, lambda a, b, ca: ref_add(a, b)),
        ("subf",    40, lambda a, b, ca: ref_subf(a, b)),
        ("addc",    10, lambda a, b, ca: ref_addc(a, b)),
        ("subfc",    8, lambda a, b, ca: ref_subfc(a, b)),
        ("adde",   138, lambda a, b, ca: ref_adde(a, b, ca)),
        ("subfe",  136, lambda a, b, ca: ref_subfe(a, b, ca)),
        ("mullw",  235, lambda a, b, ca: ref_mullw(a, b)),
        ("mulld",  233, lambda a, b, ca: ref_mulld(a, b)),
        ("mulhw",   75, lambda a, b, ca: ref_mulhw(a, b)),
        ("mulhwu",  11, lambda a, b, ca: ref_mulhwu(a, b)),
        ("mulhd",   73, lambda a, b, ca: ref_mulhd(a, b)),
        ("mulhdu",   9, lambda a, b, ca: ref_mulhdu(a, b)),
    ]
    for name, xo, ref in xo_ops:
        uses_ca = name in ("adde", "subfe")
        sets_ca = name in ("addc", "subfc", "adde", "subfe")
        for a, b in pairs():
            for ca in ((0, 1) if uses_ca else (None,)):
                v, cout = ref(a, b, ca or 0)
                mask = MASK32 if name in ("mulhw", "mulhwu") else MASK64
                case(f"{name} a={a:#x} b={b:#x} ca={ca}",
                     xo_form(xo, R[0], R[1], R[2]),
                     {R[1]: a, R[2]: b}, [(R[0], v, mask)],
                     in_ca=ca, exp_ca=(cout if sets_ca else None))

    # --- OE-form (oe=1) encodings of adde/subfe/mulhw/mulhwu ---------------
    # This lifter does not track XER[OV]/[SO] for ANY OE-form op (see add,
    # subf, mullw, addc, subfc above and addme/subfme/subfze below, none of
    # which write OV either) -- so the OE-form must be lifted identically to
    # the plain form: same result, same XER[CA] behavior where applicable.
    # These cases encode the o/o. mnemonics (oe=1 in the XO-form word, per
    # ppu_disasm's "if oe: mne += 'o'") and reuse the plain-form reference
    # functions, since the expected result does not change with OE.
    # mulhw/mulhwu have no architected OE form at all (PowerISA gives OE only
    # to mullw/mulld); XO=75/11 with OE=1 is a reserved encoding that
    # ppu_disasm's shared decode still labels mulhwo/mulhwuo, so the case
    # here is a guard against the lifter mishandling that reserved encoding
    # (e.g. falling through to the unhandled-opcode TODO stub).
    oe_ops = [
        ("adde",   138, lambda a, b, ca: ref_adde(a, b, ca), True, True),
        ("subfe",  136, lambda a, b, ca: ref_subfe(a, b, ca), True, True),
        ("mulhw",   75, lambda a, b, ca: ref_mulhw(a, b), False, False),
        ("mulhwu",  11, lambda a, b, ca: ref_mulhwu(a, b), False, False),
    ]
    for name, xo, ref, uses_ca, sets_ca in oe_ops:
        for a, b in pairs():
            for ca in ((0, 1) if uses_ca else (None,)):
                v, cout = ref(a, b, ca or 0)
                mask = MASK32 if name in ("mulhw", "mulhwu") else MASK64
                case(f"{name}o a={a:#x} b={b:#x} ca={ca}",
                     xo_form(xo, R[0], R[1], R[2], oe=1),
                     {R[1]: a, R[2]: b}, [(R[0], v, mask)],
                     in_ca=ca, exp_ca=(cout if sets_ca else None))

    for name, xo, ref in [("addme", 234, ref_addme), ("addze", 202, ref_addze),
                          ("subfme", 232, ref_subfme), ("subfze", 200, ref_subfze)]:
        for a in E64[:8]:
            for ca in (0, 1):
                v, cout = ref(a, ca)
                case(f"{name} a={a:#x} ca={ca}",
                     xo_form(xo, R[0], R[1], 0),
                     {R[1]: a}, [(R[0], v, MASK64)], in_ca=ca, exp_ca=cout)

    for a in (0, 1, MASK64, 0x8000000000000000):
        v, _ = ref_neg(a)
        case(f"neg a={a:#x}", xo_form(104, R[0], R[1], 0), {R[1]: a}, [(R[0], v, MASK64)])

    # divides: defined-result vectors + UNDEFINED vectors as no-crash probes
    for name, xo, ref, m in [("divw", 491, ref_divw, MASK32), ("divwu", 459, ref_divwu, MASK32),
                             ("divd", 489, ref_divd, MASK64), ("divdu", 457, ref_divdu, MASK64)]:
        for a, b in [(100, 7), (MASK64, 3), (0x80000000, 0xFFFFFFFF),
                     (0x7FFFFFFF, 2), (5, MASK64)]:
            v, _ = ref(a, b)
            if v is not None:
                case(f"{name} a={a:#x} b={b:#x}", xo_form(xo, R[0], R[1], R[2]),
                     {R[1]: a, R[2]: b}, [(R[0], v, m)])
        for a, b in [(1, 0), (0x8000000000000000, MASK64), (0x80000000, 0xFFFFFFFF00000000 | MASK32)]:
            case(f"{name} UNDEF a={a:#x} b={b:#x}", xo_form(xo, R[0], R[1], R[2]),
                 {R[1]: a, R[2]: b}, [], may_trap=True)

    # --- X-form logicals / extends / counts ------------------------------
    for name, xo in [("and", 28), ("or", 444), ("xor", 316), ("nand", 476),
                     ("nor", 124), ("andc", 60), ("orc", 412), ("eqv", 284)]:
        for a, b in pairs(3):
            v, _ = ref_logic(name, a, b)
            case(f"{name} a={a:#x} b={b:#x}", x_logic(xo, R[0], R[1], R[2]),
                 {R[0]: a, R[2]: b}, [(R[1], v, MASK64)])

    for name, xo, ref in [("extsb", 954, ref_extsb), ("extsh", 922, ref_extsh),
                          ("extsw", 986, ref_extsw),
                          ("cntlzw", 26, ref_cntlzw), ("cntlzd", 58, ref_cntlzd)]:
        for a in [0, 1, 0x80, 0x7F, 0xFF, 0x8000, 0xFFFF, 0x80000000, MASK32,
                  0x8000000000000000, MASK64, 0x40000000, 0x0000000100000000]:
            v, _ = ref(a)
            case(f"{name} a={a:#x}", x_logic(xo, R[0], R[1], 0),
                 {R[0]: a}, [(R[1], v, MASK64)])

    # --- shifts -----------------------------------------------------------
    for name, xo, ref in [("slw", 24, ref_slw), ("srw", 536, ref_srw),
                          ("sld", 27, ref_sld), ("srd", 539, ref_srd)]:
        for a in (0x1, 0x80000000, MASK32, 0x8000000000000000, MASK64):
            for n in (0, 1, 31, 32, 33, 63, 64):
                v, _ = ref(a, n)
                case(f"{name} a={a:#x} n={n}", x_logic(xo, R[0], R[1], R[2]),
                     {R[0]: a, R[2]: n}, [(R[1], v, MASK64)])

    for a in (0x1, 0x80000000, 0xFFFFFFFF, 0x80000001, 0x7FFFFFFF, 0xFFFFFFFF80000000):
        for sh in (0, 1, 4, 31):
            v, ca = ref_srawi(a, sh)
            case(f"srawi a={a:#x} sh={sh}",
                 (31 << 26) | (R[0] << 21) | (R[1] << 16) | (sh << 11) | (824 << 1),
                 {R[0]: a}, [(R[1], v, MASK64)], exp_ca=ca)
        for n in (0, 1, 31, 32, 40):
            v, ca = ref_sraw(a, n)
            case(f"sraw a={a:#x} n={n}", x_logic(792, R[0], R[1], R[2]),
                 {R[0]: a, R[2]: n}, [(R[1], v, MASK64)], exp_ca=ca)
    for a in (0x1, 0x8000000000000000, MASK64, 0x8000000000000001):
        for sh in (0, 1, 32, 63):
            v, ca = ref_sradi(a, sh)
            case(f"sradi a={a:#x} sh={sh}", xs_sradi(R[0], R[1], sh),
                 {R[0]: a}, [(R[1], v, MASK64)], exp_ca=ca)

    # --- rotates ----------------------------------------------------------
    for a in (0x12345678, 0x80000001, MASK32, 0xFEDCBA9876543210):
        for sh, mb, me in [(0, 0, 31), (1, 0, 31), (13, 5, 20), (16, 16, 31),
                           (4, 28, 3), (31, 31, 0), (0, 31, 31)]:   # incl. mb>me wraps
            v, _ = ref_rlwinm(a, sh, mb, me)
            case(f"rlwinm a={a:#x} sh={sh} mb={mb} me={me}",
                 m_form(21, R[0], R[1], sh, mb, me),
                 {R[0]: a}, [(R[1], v, MASK32)])
            r0 = 0xAAAAAAAABBBBBBBB
            v2, _ = ref_rlwimi(r0, a, sh, mb, me)
            case(f"rlwimi a={a:#x} sh={sh} mb={mb} me={me}",
                 m_form(20, R[0], R[1], sh, mb, me),
                 {R[0]: a, R[1]: r0}, [(R[1], v2, MASK32)])
    for a in (0x123456789ABCDEF0, 0x8000000000000001, MASK64):
        for sh, mbe in [(0, 0), (0, 63), (1, 0), (17, 5), (32, 31), (63, 1), (40, 63)]:
            v, _ = ref_rldicl(a, sh, mbe)
            case(f"rldicl a={a:#x} sh={sh} mb={mbe}", md_form(0, R[0], R[1], sh, mbe),
                 {R[0]: a}, [(R[1], v, MASK64)])
            v, _ = ref_rldicr(a, sh, mbe)
            case(f"rldicr a={a:#x} sh={sh} me={mbe}", md_form(1, R[0], R[1], sh, mbe),
                 {R[0]: a}, [(R[1], v, MASK64)])
        for sh, mb in [(8, 4), (0, 0), (32, 16)]:
            if mb <= 63 - sh:
                r0 = 0xCCCCCCCCDDDDDDDD
                v, _ = ref_rldimi(r0, a, sh, mb)
                case(f"rldimi a={a:#x} sh={sh} mb={mb}", md_form(3, R[0], R[1], sh, mb),
                     {R[0]: a, R[1]: r0}, [(R[1], v, MASK64)])

    # --- D-form immediates (negative-immediate class) ---------------------
    for a in (0, 5, MASK64, 0x7FFFFFFFFFFFFFFF):
        for imm in (0, 1, -1, -4, 0x7FFF, -0x8000):
            v, _ = ref_addi(a, imm)
            case(f"addi a={a:#x} imm={imm}", d_form(14, R[0], R[1], imm),
                 {R[1]: a}, [(R[0], v, MASK64)])
            v, _ = ref_addi(a, imm << 16)
            case(f"addis a={a:#x} imm={imm}", d_form(15, R[0], R[1], imm),
                 {R[1]: a}, [(R[0], v, MASK64)])
            v, ca = ref_addic(a, imm if imm >= 0 else (imm & MASK64))
            case(f"addic a={a:#x} imm={imm}", d_form(12, R[0], R[1], imm),
                 {R[1]: a}, [(R[0], v, MASK64)], exp_ca=ca)
            v, ca = ref_subfic(a, imm if imm >= 0 else (imm & MASK64))
            case(f"subfic a={a:#x} imm={imm}", d_form(8, R[0], R[1], imm),
                 {R[1]: a}, [(R[0], v, MASK64)], exp_ca=ca)
            v, _ = ref_mulli(a, imm)
            case(f"mulli a={a:#x} imm={imm}", d_form(7, R[0], R[1], imm),
                 {R[1]: a}, [(R[0], v, MASK64)])

    # --- compares (CR field placement; cr0 and cr7) -----------------------
    for a, b in [(0, 0), (1, 2), (2, 1), (MASK64, 1), (0x80000000, 0x7FFFFFFF),
                 (0xFFFFFFFF80000000, 0x7FFFFFFF)]:
        for bf in (0, 7):
            shift = 28 - bf * 4
            case(f"cmpd bf={bf} a={a:#x} b={b:#x}", cmp_form(0, bf, 1, R[1], R[2]),
                 {R[1]: a, R[2]: b}, [], exp_cr=(cr_nibble_signed(a, b), shift))
            case(f"cmpw bf={bf} a={a:#x} b={b:#x}", cmp_form(0, bf, 0, R[1], R[2]),
                 {R[1]: a, R[2]: b}, [], exp_cr=(cr_nibble_signed32(a, b), shift))
            case(f"cmpld bf={bf} a={a:#x} b={b:#x}", cmp_form(32, bf, 1, R[1], R[2]),
                 {R[1]: a, R[2]: b}, [], exp_cr=(cr_nibble_unsigned(a, b, 64), shift))
            case(f"cmplw bf={bf} a={a:#x} b={b:#x}", cmp_form(32, bf, 0, R[1], R[2]),
                 {R[1]: a, R[2]: b}, [], exp_cr=(cr_nibble_unsigned(a, b, 32), shift))
        case(f"cmpdi a={a:#x}", cmpi_form(11, 0, 1, R[1], 1),
             {R[1]: a}, [], exp_cr=(cr_nibble_signed(a, 1), 28))
        case(f"cmpwi a={a:#x}", cmpi_form(11, 0, 0, R[1], 1),
             {R[1]: a}, [], exp_cr=(cr_nibble_signed32(a, 1), 28))

    # --- Rc=1 CR0 recording ------------------------------------------------
    for a, b in [(1, 1), (0, 0), (MASK64, 1), (0x8000000000000000, 0)]:
        v, _ = ref_add(a, b)
        nib = 8 if s64(v) < 0 else (4 if s64(v) > 0 else 2)
        case(f"add. a={a:#x} b={b:#x}", xo_form(266, R[0], R[1], R[2], rc=1),
             {R[1]: a, R[2]: b}, [(R[0], v, MASK64)], exp_cr=(nib, 28))

    # --- FP D-form load/store-with-update RA writeback ---------------------
    # lfsu/lfdu/stfsu/stfdu (opcodes 49/51/53/55) sat in the plain lfs/lfd/
    # stfs/stfd handling, so the access happened but RA never got EA written
    # back. PowerISA_V2.03_Final_Public.pdf p.129 (Load Floating-Point Single
    # with Update), p.130 (...Double with Update), p.132 (Store
    # Floating-Point Single with Update) and p.133 (...Double with Update)
    # all give RA <- EA as part of the update form and all four state RA=0
    # is itself an invalid instruction on these forms, so no rA=0 guard
    # belongs in the update handlers.
    pi_bits = struct.unpack(">Q", struct.pack(">d", 3.14159265358979))[0]
    fp_val = 2.5   # exactly representable in both float and double
    fp_double_bits = struct.unpack(">Q", struct.pack(">d", fp_val))[0]
    fp_float_bytes = struct.pack(">f", fp_val)

    # lfsu f7,0x10(r3): single-load-with-update -- checks the widened double
    # bits AND the updated RA.
    case("lfsu loaded single widened and ra writeback", d_form(49, 7, 3, 0x10),
         {3: 0x4000}, [(3, 0x4010, MASK64)],
         in_mem={0x4010: fp_float_bytes},
         exp_fpr=[(7, fp_double_bits)])

    # lfdu f8,0x40(r4): checks BOTH the loaded double bits and the updated RA.
    case("lfdu loaded double and ra writeback", d_form(51, 8, 4, 0x40),
         {4: 0x5000}, [(4, 0x5040, MASK64)],
         in_mem={0x5040: struct.pack(">Q", pi_bits)},
         exp_fpr=[(8, pi_bits)])

    # stfsu f9,0x30(r5): checks BOTH the stored float bytes and the updated RA.
    case("stfsu stored float and ra writeback", d_form(53, 9, 5, 0x30),
         {5: 0x6000}, [(5, 0x6030, MASK64)],
         in_fpr={9: fp_double_bits},
         exp_mem={0x6030: fp_float_bytes})

    # stfdu f11,0x20(r12): double-store-with-update -- checks BOTH the stored
    # double bytes and the updated RA.
    case("stfdu stored double and ra writeback", d_form(55, 11, 12, 0x20),
         {12: 0x8000}, [(12, 0x8020, MASK64)],
         in_fpr={11: pi_bits},
         exp_mem={0x8020: struct.pack(">Q", pi_bits)})

    # lfd f10,0x20(r6): non-update regression check -- RA must be left alone.
    case("lfd non-update leaves ra untouched", d_form(50, 10, 6, 0x20),
         {6: 0x7000}, [(6, 0x7000, MASK64)],
         in_mem={0x7020: struct.pack(">Q", pi_bits)},
         exp_fpr=[(10, pi_bits)])

    # --- Memory barriers -------------------------------------------------
    # What a barrier is FOR cannot be tested here: this driver is one thread,
    # and a fence's whole effect is on what a second one observes. What can be
    # tested, and is what regressed the day these were no-ops, is the rest of
    # it: that the barrier reaches the compiler as a real fence (checked as
    # text by check_barrier_lowering below and asserted again against the
    # generated driver in emit_c), that the fence COMPILES in the same
    # translation unit as the lifted code on every host toolchain, that it
    # runs, and that it changes no architected state on the way past. The last
    # is the trap a hand-written fence macro falls into -- one that clobbers a
    # scratch register, or that a compiler turns into a call with its own
    # side effects, would corrupt the guest for the sake of ordering it.
    for nm, word in (("sync", sync_form(0)), ("lwsync", sync_form(1)),
                     ("ptesync", sync_form(2)), ("eieio", EIEIO_WORD),
                     ("isync", ISYNC_WORD)):
        case(f"{nm} leaves gprs, ca and cr alone", word,
             {3: 0x0123456789ABCDEF, 4: MASK64, 5: 0},
             [(3, 0x0123456789ABCDEF, MASK64), (4, MASK64, MASK64),
              (5, 0, MASK64)],
             in_ca=1, exp_ca=1, exp_cr=(0, 28))

build_cases()

def build_vcases():
    VD, VB = 2, 5   # arbitrary distinct vector registers; VD != VB probes aliasing-free operation

    # Input vectors span: all-positive, all-negative (top bit set in every
    # lane), and a mixed-sign lane pattern, so each unpack's sign-extension
    # is exercised on both a 0-extend and a 1-extend path per lane.
    vb_h_pos = bytes(range(1, 17))                                    # 8 positive halfwords
    vb_h_neg = bytes([0xFF, 0x80] * 8)                                 # 8 negative halfwords (-128)
    vb_h_mix = struct.pack(">8h", 1, -1, 0x7FFF, -0x8000, 0, -2, 100, -100)
    vb_b_pos = bytes(range(1, 17))                                     # 16 positive bytes
    vb_b_neg = bytes([0x80] * 16)                                      # 16 negative bytes (-128)
    vb_b_mix = bytes([1, 0xFF, 0x7F, 0x80, 0, 2, 0xFE, 3,
                      0x81, 0x01, 0x7E, 0x00, 0xFF, 0x02, 0x80, 0x10])

    for label, vb in [("pos", vb_h_pos), ("neg", vb_h_neg), ("mix", vb_h_mix)]:
        vcase(f"vupkhsh {label}", vx_form(590, VD, 0, VB), VB, vb, VD, ref_vupkhsh(vb))
        vcase(f"vupklsh {label}", vx_form(718, VD, 0, VB), VB, vb, VD, ref_vupklsh(vb))
    for label, vb in [("pos", vb_b_pos), ("neg", vb_b_neg), ("mix", vb_b_mix)]:
        vcase(f"vupkhsb {label}", vx_form(526, VD, 0, VB), VB, vb, VD, ref_vupkhsb(vb))
        vcase(f"vupklsb {label}", vx_form(654, VD, 0, VB), VB, vb, VD, ref_vupklsb(vb))

    # --- VMX per-lane byte-order discrimination cases -----------------------
    # (ppu: vmx element wise ops read big endian lanes fix). Each pair below
    # is chosen so the PRE-FIX (native-cast) lifter and the POST-FIX
    # (vrh/vrw/vrf accessor) lifter compute DIFFERENT results -- i.e. these
    # fail on a revert of just the lifter change (see the discrimination
    # count in the PR description), unlike an equality compare or a splat,
    # where a byte-swap is either invariant or cancels out.

    # vcmpgtsw: true 256 > 2, but a native (unswapped) 32-bit read sees BE
    # bytes 00 00 01 00 / 00 00 00 02 as 0x00010000 / 0x02000000 -- 65536 >
    # 33554432 is false. This is the exact audit example. Lanes 1-3 are a
    # sanity/equal-value check (not part of the discriminating lane). xo=902
    # with Rc=0 (bit 10 of the 11-bit xo field clear) decodes as "vcmpgtsw"
    # with no dot -- the case name below must match exactly.
    vcase("vcmpgtsw mixed", vx_form(902, 2, 0, 1),
          1, be_w([2, 10, 1, 7]), 2, be_w([0xFFFFFFFF, 0, 0, 0]),
          va_reg=0, va_bytes=be_w([256, 10, 0, 7]))

    # vcmpgtsh: same 256-vs-2 audit example at halfword width (native 16-bit
    # read of BE bytes 01 00 / 00 02 sees 0x0001 / 0x0200 -- 1 > 512 is false).
    vcase("vcmpgtsh mixed", vx_form(838, 2, 0, 1),
          1, be_h([2, 10, 1, 7, 5, 5, 5, 5]), 2, be_h([0xFFFF, 0, 0, 0, 0, 0, 0, 0]),
          va_reg=0, va_bytes=be_h([256, 10, 0, 7, 5, 5, 5, 5]))

    # vadduwm: values straddling a byte boundary (0xFF + 0x01 = 0x100). A
    # native (unswapped) add sees BE bytes 00 00 00 FF / 00 00 00 01 as
    # 0xFF000000 / 0x01000000; that sum overflows 32 bits and wraps to 0,
    # not 0x100. (0x100+0x100 alone does NOT discriminate here -- neither
    # representation carries across a byte boundary for that pair, so it is
    # included only as a non-discriminating sanity lane; 0xFFFFFFFF+1 is a
    # second, stronger discriminating lane: true result 0, native-read result
    # 0xFFFFFF00.)
    vcase("vadduwm canary", vx_form(128, 2, 0, 1),
          1, be_w([0x01, 0x100, 1, 0]), 2, be_w([0x100, 0x200, 0, 0]),
          va_reg=0, va_bytes=be_w([0xFF, 0x100, 0xFFFFFFFF, 0]))

    # vmaddfp: vD = vA*vC + vB with exact 2.0-family values (2.0*3.0+1.0=7.0).
    # A native float* cast on raw-BE storage reinterprets 2.0's bytes
    # (40 00 00 00) as a subnormal near zero, so the pre-fix product/sum is
    # nowhere near 7.0. Raw encoding fields: RA=vA (mult. operand 1, "va"
    # here), RB=vC (mult. operand 2 -- the mandatory vb_reg/vb_bytes below is
    # actually the ADD operand vB; RC=vC is the optional vc_reg/vc_bytes),
    # per ppu_lifter.py's vmaddfp comment ("operand order is vD, vA, vC, vB").
    vcase("vmaddfp canary", va_form(46, 2, 0, 1, 3),
          1, be_f([1.0, 1.0, 1.0, 1.0]), 2, be_f([7.0, 7.0, 7.0, 7.0]),
          va_reg=0, va_bytes=be_f([2.0, 2.0, 2.0, 2.0]),
          vc_reg=3, vc_bytes=be_f([3.0, 3.0, 3.0, 3.0]))

    # vspltw/vsplth of a multi-byte value: included per the audit's requested
    # coverage, but these do NOT discriminate the bug (see ppu_lifter.py's
    # comment on vspltw) -- a splat only copies an existing lane's raw bytes
    # to other lanes with no arithmetic in between, so reading and writing
    # with the same (even wrong) reinterpretation cancels out and the
    # transferred bytes are correct either way. Kept green across the
    # revert-and-recount step as a deliberate non-discriminating control.
    vcase("vspltw w=1 canary", vx_form(652, 2, 1, 5),
          5, be_w([0x12345678, 0x9ABCDEF0, 0x11111111, 0x22222222]),
          2, be_w([0x9ABCDEF0] * 4))
    vcase("vsplth w=3 canary", vx_form(588, 2, 3, 5),
          5, be_h([0x1234, 0x5678, 0x9ABC, 0xDEF0, 0x1111, 0x2222, 0x3333, 0x4444]),
          2, be_h([0xDEF0] * 8))

    # vmaxfp / vminfp read host floats until GH3 needed them (292 sites, every
    # Havok AABB). 1.0 vs 2.0 discriminates: native reads of the BE bytes are
    # denormals ordered the other way round. The NaN and +-0 lanes pin the VMX
    # rules (NaN operand propagates; max prefers +0, min prefers -0).
    NAN = struct.unpack(">f", b"\x7f\xc0\x00\x00")[0]
    vcase("vmaxfp canary", vx_form(1034, 2, 0, 1),
          1, be_f([2.0, -2.0, 5.0, -0.0]), 2, be_f([2.0, -1.0, NAN, 0.0]),
          va_reg=0, va_bytes=be_f([1.0, -1.0, NAN, 0.0]))
    vcase("vminfp canary", vx_form(1098, 2, 0, 1),
          1, be_f([2.0, -2.0, NAN, -0.0]), 2, be_f([1.0, -2.0, NAN, -0.0]),
          va_reg=0, va_bytes=be_f([1.0, -1.0, 5.0, 0.0]))
    # vrfin/vrfiz had no lowering (a TODO comment: vD unchanged). Ties to even.
    vcase("vrfin", vx_form(522, 2, 0, 1),
          1, be_f([1.5, 2.5, -1.5, 2.4]), 2, be_f([2.0, 2.0, -2.0, 2.0]))
    vcase("vrfiz", vx_form(586, 2, 0, 1),
          1, be_f([1.5, 2.5, -1.5, -2.7]), 2, be_f([1.0, 2.0, -1.0, -2.0]))
    # vcmpbfp: lane 0 in bounds, 1 above (+b), 2 below (-b), 3 NaN (both).
    vcase("vcmpbfp", vx_form(966, 2, 0, 1),
          1, be_f([2.0, 2.0, 2.0, 2.0]),
          2, be_w([0, 0x80000000, 0x40000000, 0xC0000000]),
          va_reg=0, va_bytes=be_f([1.0, 3.0, -3.0, NAN]))

build_vcases()

# ---------------------------------------------------------------------------
# Mixed-state cases (XCASES): one instruction run against any of GPRs, VRs,
# FPRs, CR/XER/FPSCR/VSCR, the reservation and stub memory, with every
# expectation computed here. This is the tranche for the instructions the
# tables above could not reach: the VMX estimates/conversions/whole-vector
# shifts (which also need VSCR in and out), the Cell unaligned vector loads
# and stores and lvsl/lvsr (memory + GPR address), the FPU ops that read or
# write FPSCR, the CR field moves, the time base, the reservation pair and
# dcbz. Expected values are PowerISA 2.02 / Cell (the conventions ppu_vmx.h
# documents: NaN operands propagate quieted, a NaN made from non-NaN operands
# is the default QNaN, VSCR[NJ] flushes denormals).
# ---------------------------------------------------------------------------

XCASES = []

def xcase(name, word, *, gpr=None, vr=None, fpr=None, mem=None, cr=None, xer=None,
          fpscr=None, vscr=None, resv=None,
          e_gpr=None, e_vr=None, e_fpr=None, e_mem=None, e_cr=None, e_fpscr=None,
          e_vscr=None, e_resv=None, comment_ok=False):
    """gpr {i: v}; vr {i: 16 bytes}; fpr {i: raw64}; mem {addr: bytes};
    resv (addr, value). Expectations: e_gpr [(i, v, mask)], e_vr {i: bytes},
    e_fpr [(i, raw64, mask)], e_mem {addr: bytes}, e_cr (value, mask),
    e_fpscr / e_vscr values, e_resv addr. comment_ok: the instruction is a
    hint whose correct lowering is a comment (memory must still be intact)."""
    XCASES.append(dict(name=name, word=word, gpr=gpr or {}, vr=vr or {}, fpr=fpr or {},
                       mem=mem or {}, cr=cr, xer=xer, fpscr=fpscr, vscr=vscr, resv=resv,
                       e_gpr=e_gpr or [], e_vr=e_vr or {}, e_fpr=e_fpr or [],
                       e_mem=e_mem or {}, e_cr=e_cr, e_fpscr=e_fpscr, e_vscr=e_vscr,
                       e_resv=e_resv, comment_ok=comment_ok))

def f32u(f):  return struct.unpack(">I", struct.pack(">f", f))[0]
def d64u(d):  return struct.unpack(">Q", struct.pack(">d", d))[0]
def f32r(d):  return struct.unpack(">f", struct.pack(">f", d))[0]   # round to single
def be_wu(vals): return be_w(vals)                                    # lanes given as raw bits

PINF32, NINF32, QNAN32 = 0x7F800000, 0xFF800000, 0x7FC00000
PINF64, NINF64, QNAN64 = 0x7FF0000000000000, 0xFFF0000000000000, 0x7FF8000000000000
VMX_NJ, VMX_SAT = 0x00010000, 0x00000001

def x31(xo, rt, ra, rb, rc=0):
    return (31 << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (xo << 1) | rc

def fp_a(op, xo5, frt, fra, frb, frc, rc=0):
    return (op << 26) | (frt << 21) | (fra << 16) | (frb << 11) | (frc << 6) | (xo5 << 1) | rc

def ref_vsl128(a, n, left):
    v = int.from_bytes(a, "big")
    v = (v << n) & ((1 << 128) - 1) if left else v >> n
    return v.to_bytes(16, "big")

def ref_vpkpx(words):
    out = []
    for w in words:
        out.append(((w >> 24) & 1) << 15 | ((w >> 19) & 0x1F) << 10
                   | ((w >> 11) & 0x1F) << 5 | ((w >> 3) & 0x1F))
    return be_h(out)

def ref_vupkpx(halves):
    out = b""
    for h in halves:
        out += bytes([0xFF if h & 0x8000 else 0, (h >> 10) & 0x1F, (h >> 5) & 0x1F, h & 0x1F])
    return out

def build_xcases():
    VD, VA, VB, VC = 2, 3, 4, 5
    seqA = bytes(range(0x00, 0x10))
    seqB = bytes(range(0x10, 0x20))

    # --- vperm / vsldoi / vsel (byte moves) --------------------------------
    ctl = bytes([0x1F, 0x00, 0x10, 0x0F, 0xE5, 0x35, 0x08, 0x18,
                 0x01, 0x11, 0xFF, 0x20, 0x07, 0x17, 0x0A, 0x1A])
    want = bytes((seqA + seqB)[c & 0x1F] for c in ctl)
    xcase("vperm control bits 0-2 ignored", va_form(43, VD, VA, VB, VC),
          vr={VA: seqA, VB: seqB, VC: ctl}, e_vr={VD: want})
    xcase("vperm vD aliases vC", va_form(43, VC, VA, VB, VC),
          vr={VA: seqA, VB: seqB, VC: ctl}, e_vr={VC: want})
    for sh in (0, 3, 15):
        xcase(f"vsldoi sh={sh}", va_form(44, VD, VA, VB, sh),
              vr={VA: seqA, VB: seqB}, e_vr={VD: (seqA + seqB)[sh:sh + 16]})
    msk = bytes([0xFF, 0x00, 0xF0, 0x0F] * 4)
    xcase("vsel", va_form(42, VD, VA, VB, VC), vr={VA: seqA, VB: seqB, VC: msk},
          e_vr={VD: bytes((a & ~c | b & c) & 0xFF for a, b, c in zip(seqA, seqB, msk))})

    # --- VMX float: estimates (exact where the true value is representable) --
    xcase("vrefp", vx_form(266, VD, 0, VB),
          vr={VB: be_f([2.0, -4.0, 0.0, -0.0])},
          e_vr={VD: be_wu([f32u(0.5), f32u(-0.25), PINF32, NINF32])})
    xcase("vrefp NaN quieted, inf", vx_form(266, VD, 0, VB),
          vr={VB: be_wu([0x7F800001, 0xFFC00123, PINF32, NINF32])},
          e_vr={VD: be_wu([0x7FC00001, 0xFFC00123, 0x00000000, 0x80000000])})
    xcase("vrefp NJ flushes denormal input", vx_form(266, VD, 0, VB), vscr=VMX_NJ,
          vr={VB: be_wu([0x00000001, 0x80400000, f32u(1.0), f32u(0.25)])},
          e_vr={VD: be_wu([PINF32, NINF32, f32u(1.0), f32u(4.0)])}, e_vscr=VMX_NJ)
    xcase("vrsqrtefp", vx_form(330, VD, 0, VB),
          vr={VB: be_f([4.0, 0.25, 0.0, -1.0])},
          e_vr={VD: be_wu([f32u(0.5), f32u(2.0), PINF32, QNAN32])})
    xcase("vrsqrtefp -0 inf NaN", vx_form(330, VD, 0, VB),
          vr={VB: be_wu([0x80000000, PINF32, f32u(16.0), 0xFF800005])},
          e_vr={VD: be_wu([NINF32, 0, f32u(0.25), 0xFFC00005])})
    xcase("vlogefp", vx_form(458, VD, 0, VB),
          vr={VB: be_f([8.0, 1.0, 0.5, 0.0])},
          e_vr={VD: be_wu([f32u(3.0), f32u(0.0), f32u(-1.0), NINF32])})
    xcase("vlogefp negative, +inf", vx_form(458, VD, 0, VB),
          vr={VB: be_wu([f32u(-1.0), PINF32, f32u(1024.0), f32u(0.125)])},
          e_vr={VD: be_wu([QNAN32, PINF32, f32u(10.0), f32u(-3.0)])})
    xcase("vexptefp", vx_form(394, VD, 0, VB),
          vr={VB: be_wu([f32u(3.0), f32u(0.0), f32u(-1.0), NINF32])},
          e_vr={VD: be_wu([f32u(8.0), f32u(1.0), f32u(0.5), 0])})
    xcase("vexptefp +inf, overflow", vx_form(394, VD, 0, VB),
          vr={VB: be_wu([PINF32, f32u(200.0), f32u(-10.0), f32u(10.0)])},
          e_vr={VD: be_wu([PINF32, PINF32, f32u(2.0 ** -10), f32u(1024.0)])})

    # --- VMX int <-> float conversions (UIMM scale in the vA field) --------
    xcase("vcfsx uimm=1", vx_form(842, VD, 1, VB),
          vr={VB: be_w([-1, 3, 0x80000000, 7])},
          e_vr={VD: be_f([-0.5, 1.5, -(2.0 ** 30), 3.5])})
    xcase("vcfsx uimm=0 rounds", vx_form(842, VD, 0, VB),
          vr={VB: be_w([0x7FFFFFFF, 0x01000001, 0, -16777217])},
          e_vr={VD: be_f([2147483648.0, 16777216.0, 0.0, -16777216.0])})
    xcase("vcfux uimm=4", vx_form(778, VD, 4, VB),
          vr={VB: be_w([0xFFFFFFFF, 16, 1, 0])},
          e_vr={VD: be_f([2.0 ** 28, 1.0, 0.0625, 0.0])})
    xcase("vctsxs saturates, sets SAT", vx_form(970, VD, 0, VB),
          vr={VB: be_f([1.9, -1.9, 3e9, -3e9])},
          e_vr={VD: be_w([1, -1, 0x7FFFFFFF, 0x80000000])}, e_vscr=VMX_SAT)
    xcase("vctsxs uimm=1 NaN->0, no SAT", vx_form(970, VD, 1, VB),
          vr={VB: be_wu([0x7FC00000, f32u(0.5), f32u(2.5), 0x80000000])},
          e_vr={VD: be_w([0, 1, 5, 0])}, e_vscr=0)
    xcase("vctsxs SAT is sticky", vx_form(970, VD, 0, VB), vscr=VMX_SAT | VMX_NJ,
          vr={VB: be_f([1.0, 2.0, 3.0, 4.0])},
          e_vr={VD: be_w([1, 2, 3, 4])}, e_vscr=VMX_SAT | VMX_NJ)
    xcase("vctuxs saturates, sets SAT", vx_form(906, VD, 0, VB),
          vr={VB: be_wu([f32u(1.9), f32u(5e9), 0x7FC00000, f32u(-2.0)])},
          e_vr={VD: be_w([1, 0xFFFFFFFF, 0, 0])}, e_vscr=VMX_SAT)
    xcase("vctuxs uimm=3 in range", vx_form(906, VD, 3, VB),
          vr={VB: be_f([1.0, 0.125, 1000.0, 0.0])},
          e_vr={VD: be_w([8, 1, 8000, 0])}, e_vscr=0)

    # --- VMX packs / unpacks -------------------------------------------------
    ha = [0x1234, 0xFF80, 0x0001, 0xABCD, 0x0100, 0x00FF, 0x8000, 0x7FFF]
    hb = [0x0011, 0x2233, 0x4455, 0x6677, 0x8899, 0xAABB, 0xCCDD, 0xEEFF]
    xcase("vpkuhum modulo, no SAT", vx_form(14, VD, VA, VB),
          vr={VA: be_h(ha), VB: be_h(hb)},
          e_vr={VD: bytes(h & 0xFF for h in ha + hb)}, e_vscr=0)
    wa = [0x01F8F8F8, 0x00000000, 0xFEFFFFFF, 0x01081018]
    wb = [0x00F80000, 0x0000F800, 0x000000F8, 0x01000000]
    xcase("vpkpx", vx_form(782, VD, VA, VB), vr={VA: be_w(wa), VB: be_w(wb)},
          e_vr={VD: ref_vpkpx(wa + wb)})
    px = [0x8000, 0x7FFF, 0x7C00, 0x03E0, 0x001F, 0xFFFF, 0x0421, 0x1234]
    xcase("vupkhpx", vx_form(846, VD, 0, VB), vr={VB: be_h(px)}, e_vr={VD: ref_vupkpx(px[:4])})
    xcase("vupklpx", vx_form(974, VD, 0, VB), vr={VB: be_h(px)}, e_vr={VD: ref_vupkpx(px[4:])})

    # --- VMX carry/borrow out and whole-vector shifts ----------------------
    xcase("vaddcuw", vx_form(384, VD, VA, VB),
          vr={VA: be_w([0xFFFFFFFF, 1, 0x80000000, 0xFFFFFFFF]),
              VB: be_w([1, 1, 0x80000000, 0])},
          e_vr={VD: be_w([1, 0, 1, 0])})
    xcase("vsubcuw", vx_form(1408, VD, VA, VB),
          vr={VA: be_w([5, 3, 0, 0x80000000]), VB: be_w([3, 5, 0, 0xFFFFFFFF])},
          e_vr={VD: be_w([1, 0, 1, 0])})
    pat = bytes([0x81, 0x42, 0x24, 0x18, 0xFF, 0x00, 0xA5, 0x5A,
                 0x01, 0x80, 0x7F, 0xFE, 0x33, 0xCC, 0x0F, 0xF0])
    for n in (0, 3, 7):
        xcase(f"vsl by {n}", vx_form(452, VD, VA, VB), vr={VA: pat, VB: bytes([n] * 16)},
              e_vr={VD: ref_vsl128(pat, n, True)})
        xcase(f"vsr by {n}", vx_form(708, VD, VA, VB), vr={VA: pat, VB: bytes([n] * 16)},
              e_vr={VD: ref_vsl128(pat, n, False)})
    for octets in (0, 5, 15):
        cnt = bytes([0xEE] * 15 + [(octets << 3) | 0x87])   # bits outside 1:4 ignored
        xcase(f"vslo by {octets}", vx_form(1036, VD, VA, VB), vr={VA: pat, VB: cnt},
              e_vr={VD: ref_vsl128(pat, 8 * octets, True)})
        xcase(f"vsro by {octets}", vx_form(1100, VD, VA, VB), vr={VA: pat, VB: cnt},
              e_vr={VD: ref_vsl128(pat, 8 * octets, False)})

    # --- VSCR moves ----------------------------------------------------------
    xcase("mfvscr", vx_form(1540, VD, 0, 0), vscr=VMX_NJ | VMX_SAT, vr={VD: seqB},
          e_vr={VD: bytes(12) + bytes([0, 1, 0, 1])})
    xcase("mtvscr", vx_form(1604, 0, 0, VB), vr={VB: bytes([0xFF] * 16)},
          e_vscr=VMX_NJ | VMX_SAT)

    # --- lvsl / lvsr: permute control from the EA's low four bits ---------
    for ra, base, rb in ((3, 0x1000, 5), (0, 0x999, 0x2003), (3, 0x1000, 0x10)):
        ea = (base if ra else 0) + rb
        sh = ea & 15
        xcase(f"lvsl RA={ra} sh={sh}", x31(6, VD, ra, 4), gpr={0: 0x999, 3: base, 4: rb},
              e_vr={VD: bytes(range(sh, sh + 16))})
        xcase(f"lvsr RA={ra} sh={sh}", x31(38, VD, ra, 4), gpr={0: 0x999, 3: base, 4: rb},
              e_vr={VD: bytes(range(16 - sh, 32 - sh))})

    # --- Cell unaligned vector loads / stores (lvlx/lvrx/stvlx/stvrx) -----
    line = bytes(range(0xA0, 0xB0))
    vsrc = bytes(range(0x10, 0x20))
    for sh in (0, 5, 15):
        ea = 0x400 + sh
        for ra in (0, 3):
            g = {0: 0x777, 3: 0x100, 4: ea if ra == 0 else ea - 0x100}
            xcase(f"lvlx RA={ra} sh={sh}", x31(519, VD, ra, 4), gpr=g, vr={VD: bytes([0xEE] * 16)},
                  mem={0x400: line}, e_vr={VD: line[sh:] + bytes(sh)})
            xcase(f"lvrx RA={ra} sh={sh}", x31(551, VD, ra, 4), gpr=g, vr={VD: bytes([0xEE] * 16)},
                  mem={0x400: line}, e_vr={VD: bytes(16 - sh) + line[:sh]})
            xcase(f"stvlx RA={ra} sh={sh}", x31(647, VD, ra, 4), gpr=g, vr={VD: vsrc},
                  mem={0x3F0: line, 0x400: line, 0x410: line},
                  e_mem={0x3F0: line, 0x400: line[:sh] + vsrc[:16 - sh], 0x410: line})
            xcase(f"stvrx RA={ra} sh={sh}", x31(679, VD, ra, 4), gpr=g, vr={VD: vsrc},
                  mem={0x3F0: line, 0x400: line, 0x410: line},
                  e_mem={0x3F0: line, 0x400: vsrc[16 - sh:] + line[sh:], 0x410: line})

    # --- dcbz zeroes the whole 128-byte line; dcbt touches nothing ----------
    blob = bytes([0xCC] * 0x100)
    xcase("dcbz RA=0", x31(1014, 0, 0, 4), gpr={0: 0x40, 4: 0x1234},
          mem={0x1180: blob}, e_mem={0x1180: bytes([0xCC] * 0x80), 0x1200: bytes(0x80)})
    xcase("dcbz RA=3", x31(1014, 0, 3, 4), gpr={3: 0x1000, 4: 0x27F},
          mem={0x1180: blob}, e_mem={0x1180: bytes([0xCC] * 0x80), 0x1200: bytes(0x80)})
    xcase("dcbt", x31(278, 0, 3, 4), gpr={3: 0x1000, 4: 0x234}, mem={0x1180: blob},
          e_mem={0x1180: blob}, e_gpr=[(3, 0x1000, MASK64), (4, 0x234, MASK64)], comment_ok=True)

    # --- FPU: estimates, select, convert, FPSCR moves -----------------------
    FT, FA, FB, FC = 1, 2, 3, 4
    xcase("fres", fp_a(59, 24, FT, 0, FB, 0), fpr={FB: d64u(4.0)}, e_fpr=[(FT, d64u(0.25), MASK64)])
    xcase("fres 1/3 single", fp_a(59, 24, FT, 0, FB, 0), fpr={FB: d64u(3.0)},
          e_fpr=[(FT, d64u(f32r(1.0 / 3.0)), MASK64)])
    xcase("fres -0", fp_a(59, 24, FT, 0, FB, 0), fpr={FB: d64u(-0.0)}, e_fpr=[(FT, NINF64, MASK64)])
    xcase("frsqrte", fp_a(63, 26, FT, 0, FB, 0), fpr={FB: d64u(4.0)}, e_fpr=[(FT, d64u(0.5), MASK64)])
    xcase("frsqrte -0", fp_a(63, 26, FT, 0, FB, 0), fpr={FB: d64u(-0.0)}, e_fpr=[(FT, NINF64, MASK64)])
    xcase("frsqrte +inf", fp_a(63, 26, FT, 0, FB, 0), fpr={FB: PINF64}, e_fpr=[(FT, 0, MASK64)])
    # sqrt of a negative is an invalid operation: the DEFAULT QNaN, positive.
    # x86 sqrtsd answers its negative "real indefinite" 0xFFF8...
    xcase("frsqrte negative -> default QNaN", fp_a(63, 26, FT, 0, FB, 0),
          fpr={FB: d64u(-1.0)}, e_fpr=[(FT, QNAN64, MASK64)])
    xcase("frsqrte NaN propagates quieted", fp_a(63, 26, FT, 0, FB, 0),
          fpr={FB: 0x7FF0000000000123}, e_fpr=[(FT, 0x7FF8000000000123, MASK64)])
    xcase("fsqrt negative -> default QNaN", fp_a(63, 22, FT, 0, FB, 0),
          fpr={FB: d64u(-4.0)}, e_fpr=[(FT, QNAN64, MASK64)])
    xcase("fsqrt", fp_a(63, 22, FT, 0, FB, 0), fpr={FB: d64u(2.25)}, e_fpr=[(FT, d64u(1.5), MASK64)])
    xcase("fsqrts negative -> default QNaN", fp_a(59, 22, FT, 0, FB, 0),
          fpr={FB: d64u(-4.0)}, e_fpr=[(FT, QNAN64, MASK64)])
    for a, pick in ((2.0, FC), (-0.0, FC), (0.0, FC), (-1.0, FB), (float("nan"), FB), (float("inf"), FC)):
        xcase(f"fsel a={a}", fp_a(63, 23, FT, FA, FB, FC),
              fpr={FA: d64u(a), FB: d64u(-7.0), FC: d64u(9.0)},
              e_fpr=[(FT, d64u(9.0 if pick == FC else -7.0), MASK64)])
    # fctiwz: only FRT[32:63] is defined (the high word is undefined)
    for b, want in ((-2.7, 0xFFFFFFFE), (2.7, 2), (3e10, 0x7FFFFFFF), (-3e10, 0x80000000),
                    (float("nan"), 0x80000000), (-0.5, 0), (2147483647.9, 0x7FFFFFFF)):
        xcase(f"fctiwz b={b}", (63 << 26) | (FT << 21) | (FB << 11) | (15 << 1),
              fpr={FB: d64u(b)}, e_fpr=[(FT, want, MASK32)])
    xcase("mffs", (63 << 26) | (FT << 21) | (583 << 1), fpscr=0x820000F8,
          fpr={FT: d64u(1.0)}, e_fpr=[(FT, 0x820000F8, MASK32)], e_fpscr=0x820000F8)
    def mtfsf(flm, rc=0): return (63 << 26) | (flm << 17) | (FB << 11) | (711 << 1) | rc
    xcase("mtfsf all fields", mtfsf(0xFF), fpscr=0, fpr={FB: 0x82000003}, e_fpscr=0x82000003)
    xcase("mtfsf field 7 only", mtfsf(0x01), fpscr=0x80000000, fpr={FB: 0xFFFFFFFF},
          e_fpscr=0x8000000F)
    xcase("mtfsf cannot set FEX/VX directly", mtfsf(0xFF), fpscr=0, fpr={FB: 0x60000000},
          e_fpscr=0)
    xcase("mtfsf. VXSNAN+VE: VX,FEX summaries, CR1", mtfsf(0xFF, 1), fpscr=0, cr=0x12345678,
          fpr={FB: 0x01000080}, e_fpscr=0x61000080, e_cr=(0x16345678, MASK32))

    # --- CR field moves ------------------------------------------------------
    xcase("mfcr (mfocrf FXM=0x20)", x31(19, 3, 0, 0) | (1 << 20) | (0x20 << 12),
          cr=0x12345678, e_gpr=[(3, 0x00300000, 0x00F00000)])
    xcase("mfcr", x31(19, 3, 0, 0), cr=0x12345678, gpr={3: MASK64},
          e_gpr=[(3, 0x12345678, MASK64)])
    xcase("mtcrf (mtocrf FXM=0x20)", x31(144, 3, 0, 0) | (1 << 20) | (0x20 << 12),
          cr=0x12345678, gpr={3: 0xFFFFFFFF}, e_cr=(0x12F45678, MASK32))
    xcase("mtcrf 0x81", x31(144, 3, 0, 0) | (0x81 << 12),
          cr=0x12345678, gpr={3: 0xA0000009}, e_cr=(0xA2345679, MASK32))

    # --- time base: mftb/mftbu and mfspr TBL/TBU (driver clock is fixed) ---
    TB = 0x0123456789ABCDEF
    def tbr(xo, spr): return (31 << 26) | (3 << 21) | (((spr & 31) << 5 | (spr >> 5)) << 11) | (xo << 1)
    xcase("mftb", tbr(371, 268), e_gpr=[(3, TB, MASK64)])
    xcase("mftbu", tbr(371, 269), e_gpr=[(3, TB >> 32, MASK64)])
    xcase("mfspr TBL", tbr(339, 268), e_gpr=[(3, TB, MASK64)])
    xcase("mfspr TBU", tbr(339, 269), e_gpr=[(3, TB >> 32, MASK64)])

    # --- reservations: lwarx/stwcx./ldarx/stdcx. (RA=0 is literal 0) ------
    w = bytes.fromhex("DEADBEEF")
    d = bytes.fromhex("0123456789ABCDEF")
    xcase("lwarx RA=0", x31(20, 3, 0, 5), gpr={0: 0x999, 5: 0x300}, mem={0x300: w},
          e_gpr=[(3, 0xDEADBEEF, MASK64)], e_resv=0x300)
    xcase("lwarx RA=4", x31(20, 3, 4, 5), gpr={4: 0x200, 5: 0x100}, mem={0x300: w},
          e_gpr=[(3, 0xDEADBEEF, MASK64)], e_resv=0x300)
    xcase("stwcx. success", x31(150, 3, 0, 5, 1), gpr={0: 0x999, 3: 0x11223344, 5: 0x300},
          mem={0x300: w}, resv=(0x300, 0xDEADBEEF), cr=0xF0000000,
          e_mem={0x300: bytes.fromhex("11223344")}, e_cr=(0x20000000, 0xF0000000), e_resv=0)
    xcase("stwcx. lost reservation, SO copied", x31(150, 3, 0, 5, 1),
          gpr={3: 0x11223344, 5: 0x300}, mem={0x300: w}, resv=(0x304, 0xDEADBEEF),
          xer=0x80000000, e_mem={0x300: w}, e_cr=(0x10000000, 0xF0000000), e_resv=0)
    xcase("ldarx RA=0", x31(84, 3, 0, 5), gpr={0: 0x999, 5: 0x308}, mem={0x308: d},
          e_gpr=[(3, 0x0123456789ABCDEF, MASK64)], e_resv=0x308)
    xcase("stdcx. success", x31(214, 3, 0, 5, 1), gpr={3: 0xA1A2A3A4A5A6A7A8, 5: 0x308},
          mem={0x308: d}, resv=(0x308, 0x0123456789ABCDEF),
          e_mem={0x308: bytes.fromhex("A1A2A3A4A5A6A7A8")}, e_cr=(0x20000000, 0xF0000000), e_resv=0)
    xcase("stdcx. lost reservation", x31(214, 3, 0, 5, 1), gpr={3: 0xA1A2A3A4A5A6A7A8, 5: 0x308},
          mem={0x308: d}, resv=(0, 0), e_mem={0x308: d}, e_cr=(0, 0xF0000000), e_resv=0)

build_xcases()

# ---------------------------------------------------------------------------
# Decode/lift-only checks: FPSCR bit ops (mtfsb0/mtfsb1/mtfsfi) and the
# VRSAVE mfspr/mtspr pair, verified directly against ppu_disasm.decode and
# PPULifter._translate. FPSCR and VRSAVE are modelled in the context: the
# FPSCR moves go through ppu_mtfsb/ppu_mtfsf, and VRSAVE reads back what was
# written to it.
# ---------------------------------------------------------------------------

def check_decode_and_lift():
    lifter = PPULifter()
    dummy = LiftedFunction(name="conf", start_addr=0, end_addr=0x10000)
    fails = [0]

    def check(label, word, expect_mn, operand_substr=None, code_substr=None):
        insn = ppu_disasm.decode(word, 0x30000)
        mn = insn.mnemonic.rstrip(".")
        if mn != expect_mn:
            print(f"FAIL {label}: decoded as {insn.mnemonic} {insn.operands} "
                  f"(word {word:#010x}), want {expect_mn}")
            fails[0] += 1
            return
        if operand_substr and operand_substr not in insn.operands:
            print(f"FAIL {label}: operands {insn.operands!r} missing {operand_substr!r}")
            fails[0] += 1
            return
        code = lifter._translate(insn, dummy)
        if code.startswith("/* TODO"):
            print(f"FAIL {label}: lifter fell through to the unhandled catch-all: {code}")
            fails[0] += 1
            return
        if code_substr and code_substr not in code:
            print(f"FAIL {label}: lifted code {code!r} missing {code_substr!r}")
            fails[0] += 1
            return
        print(f"[fpscr/vrsave] ok {label}: {insn.mnemonic} {insn.operands} -> {code}")

    check("mtfsb0", fp_x_form(70, 5), "mtfsb0", code_substr="ppu_mtfsb(ctx, 5, 0)")
    check("mtfsb1", fp_x_form(38, 5), "mtfsb1", code_substr="ppu_mtfsb(ctx, 5, 1)")
    check("mtfsfi", fp_x_form(134, 5), "mtfsfi", code_substr="ppu_mtfsf(ctx, 0x40u, 0x00000000u)")
    check("mfspr VRSAVE", spr_form(339, 3, 256), "mfspr",
          operand_substr="VRSAVE", code_substr="ctx->gpr[3] = ctx->vrsave")
    check("mtspr VRSAVE", spr_form(467, 3, 256), "mtspr",
          operand_substr="VRSAVE", code_substr="ctx->vrsave = (uint32_t)ctx->gpr[3]")

    n_ok = 5 - fails[0]
    print(f"[fpscr/vrsave] {n_ok} checks passed, {fails[0]} FAILED")
    return fails[0] == 0

# ---------------------------------------------------------------------------
# Memory barriers: the decode and the fence each one lowers to.
#
# The CASES driver runs a barrier and checks it disturbs nothing, which is
# necessary and nowhere near sufficient -- a barrier lowered back to a no-op
# passes every one of those checks. What says the ordering is really there is
# the text: WHICH fence each mnemonic emits, and that the three XO-598 forms
# are told apart before the lifter ever sees them. sync and lwsync are one bit
# apart in the encoding and a whole barrier apart in what they cost.
# ---------------------------------------------------------------------------

BARRIERS = [
    # word,            mnemonic,  the fence it must lower to
    (sync_form(0),     "sync",    "PPU_FENCE(seq_cst)"),
    (sync_form(1),     "lwsync",  "PPU_FENCE(acq_rel)"),
    (sync_form(2),     "ptesync", "PPU_FENCE(seq_cst)"),
    (EIEIO_WORD,       "eieio",   "PPU_FENCE(release)"),
    (ISYNC_WORD,       "isync",   "PPU_FENCE(acquire)"),
]

def check_barrier_lowering():
    lifter = PPULifter()
    dummy = LiftedFunction(name="conf", start_addr=0, end_addr=0x10000)
    fails = 0

    for word, want_mn, want_fence in BARRIERS:
        insn = ppu_disasm.decode(word, 0x30000)
        if insn.mnemonic != want_mn:
            print(f"FAIL barrier {want_mn}: word {word:#010x} decoded as "
                  f"{insn.mnemonic!r}")
            fails += 1
            continue
        code = lifter._translate(insn, dummy)
        if want_fence not in code:
            print(f"FAIL barrier {want_mn}: lifted to {code!r}, want "
                  f"{want_fence!r} -- a barrier that lowers to nothing is the "
                  f"bug this checks for")
            fails += 1
            continue
        print(f"[barriers] ok {want_mn}: {insn.mnemonic} -> {code}")

    # The macro itself has to reach the lifted code, and it has to carry both
    # spellings: the split output is C++, --single-file output and the smoke
    # title are C.
    wanted = ("define PPU_FENCE(o)", "std::atomic_thread_fence",
              "atomic_thread_fence(memory_order_##o)", "<atomic>",
              "<stdatomic.h>")
    for want in wanted:
        if want not in HEADER_PREAMBLE:
            print(f"FAIL barrier preamble: header preamble is missing {want!r}")
            fails += 1

    n = len(BARRIERS) + len(wanted)
    print(f"[barriers] {n - fails} checks passed, {fails} FAILED")
    return fails == 0

# ---------------------------------------------------------------------------
# C driver generation
# ---------------------------------------------------------------------------

def _c_bytes(blob):
    return ", ".join(f"0x{b:02X}" for b in blob)

def emit_xcases(out, lifter, dummy):
    """Emit XCASES into the driver; returns how many were skipped (each skip
    is reported on stdout, as for the other tables)."""
    n_skip = 0
    for i, c in enumerate(XCASES):
        insn = ppu_disasm.decode(c["word"], 0x40000 + i * 4)
        exp_mn = c["name"].split()[0].rstrip(".")
        if insn.mnemonic.rstrip(".") != exp_mn:
            print(f"ENCODING mismatch for {c['name']!r}: decoded as "
                  f"{insn.mnemonic} {insn.operands} (word {c['word']:#010x}) -- case skipped")
            n_skip += 1
            continue
        code = lifter._translate(insn, dummy)
        if code.startswith("/*") and not c["comment_ok"]:
            print(f"UNHANDLED by lifter: {c['name']!r} -> {code[:60]} -- case skipped")
            n_skip += 1
            continue
        nm = c["name"].replace('"', "'")
        out.append(f'    {{ /* xcase {i}: {nm} | {insn.mnemonic} {insn.operands} */')
        out.append("      memset(ctx, 0, sizeof(*ctx)); memset(g_vm_stub, 0, sizeof(g_vm_stub));")
        for reg, val in c["gpr"].items():
            out.append(f"      ctx->gpr[{reg}] = 0x{val:016X}ULL;")
        for reg, blob in c["vr"].items():
            out.append(f"      {{ static const uint8_t _v[16] = {{ {_c_bytes(blob)} }}; "
                       f"memcpy(&ctx->vr[{reg}], _v, 16); }}")
        for reg, bits in c["fpr"].items():
            out.append(f"      {{ uint64_t _b = 0x{bits:016X}ULL; memcpy(&ctx->fpr[{reg}], &_b, 8); }}")
        for addr, blob in c["mem"].items():
            out.append(f"      {{ static const uint8_t _m[{len(blob)}] = {{ {_c_bytes(blob)} }}; "
                       f"memcpy(g_vm_stub + VMOFF(0x{addr:X}), _m, {len(blob)}); }}")
        for field in ("cr", "xer", "fpscr", "vscr"):
            if c[field] is not None:
                out.append(f"      ctx->{field} = 0x{c[field]:08X}u;")
        if c["resv"] is not None:
            out.append(f"      ctx->reserve_addr = 0x{c['resv'][0]:X}ULL; "
                       f"ctx->reserve_value = 0x{c['resv'][1]:X}ULL;")
        out.append(f"      {code}")
        for reg, val, mask in c["e_gpr"]:
            out.append(f'      check_reg("{nm}", {reg}, ctx->gpr[{reg}], 0x{val:016X}ULL, 0x{mask:016X}ULL);')
        for reg, blob in c["e_vr"].items():
            out.append(f"      {{ static const uint8_t _w[16] = {{ {_c_bytes(blob)} }}; "
                       f'check_vr("{nm}", (const uint8_t*)&ctx->vr[{reg}], _w); }}')
        for reg, bits, mask in c["e_fpr"]:
            out.append(f"      {{ uint64_t _g; memcpy(&_g, &ctx->fpr[{reg}], 8); "
                       f'check_fpr("{nm}", {reg}, _g & 0x{mask:016X}ULL, 0x{bits & mask:016X}ULL); }}')
        for addr, blob in c["e_mem"].items():
            out.append(f"      {{ static const uint8_t _w[{len(blob)}] = {{ {_c_bytes(blob)} }}; "
                       f'check_mem("{nm}", 0x{addr:X}ULL, g_vm_stub + VMOFF(0x{addr:X}), _w, {len(blob)}); }}')
        if c["e_cr"] is not None:
            val, mask = c["e_cr"]
            out.append(f'      check_reg("{nm} CR", -1, ctx->cr, 0x{val:08X}ULL, 0x{mask:08X}ULL);')
        if c["e_fpscr"] is not None:
            out.append(f'      check_reg("{nm} FPSCR", -1, ctx->fpscr, 0x{c["e_fpscr"]:08X}ULL, 0xFFFFFFFFULL);')
        if c["e_vscr"] is not None:
            out.append(f'      check_reg("{nm} VSCR", -1, ctx->vscr, 0x{c["e_vscr"]:08X}ULL, 0xFFFFFFFFULL);')
        if c["e_resv"] is not None:
            out.append(f'      check_reg("{nm} reserve_addr", -1, ctx->reserve_addr, '
                       f'0x{c["e_resv"]:X}ULL, 0xFFFFFFFFULL);')
        out.append("    }")
    return n_skip

def emit_c(path):
    lifter = PPULifter()
    dummy = LiftedFunction(name="conf", start_addr=0, end_addr=0x10000)
    pre = lifter._preamble_lines()
    # Replace the generated-header include with the real (small) context
    # header. PPU_FENCE goes in behind it, taken from the lifter rather than
    # written out again: this driver is the one consumer of lifted statements
    # that does NOT include a generated ppu_recomp.h, so it would otherwise be
    # the one place where the fence could be spelt differently from the code
    # under test, which is the same as not testing it.
    pre[0] = pre[0].replace('#include "ppu_recomp.h"',
                            '#include "ppu_context.h"\n#include <stdint.h>\n'
                            + FENCE_PREAMBLE)
    out = ["/* Auto-generated by tools/test_ppu_lift.py -- conformance driver. */"]
    out.append("#define _CRT_SECURE_NO_WARNINGS")
    # The lifted signatures spell the context as `ppu_context* PPU_CTXR ctx PPU_NOESC`; this driver does not
    # include the generated header that defines them, and it does not test the restrict build, so both are empty.
    out.append("#define PPU_CTXR")
    out.append("#define PPU_NOESC")
    # The driver's vm_read*/vm_write* are its own functions on g_vm_stub (below),
    # and its statements run outside a lifted function, so the preamble must
    # not route them to the header's inline paths and PPU_MM_SNAP's copy.
    out.append("#define PPU_NO_INLINE_LOADS")
    out.extend(pre)
    out.append("""
static int g_fail = 0, g_pass = 0, g_skip = 0;
static ppu_context g_ctx;

static void check_reg(const char* name, int reg, uint64_t got, uint64_t want, uint64_t mask) {
    if ((got & mask) != (want & mask)) {
        printf("FAIL %s: r%d = 0x%016llX want 0x%016llX (mask 0x%016llX)\\n",
               name, reg, (unsigned long long)got, (unsigned long long)want,
               (unsigned long long)mask);
        g_fail++;
    } else g_pass++;
}
static void check_ca(const char* name, uint32_t xer, int want) {
    int got = (xer >> 29) & 1;
    if (got != want) { printf("FAIL %s: XER[CA] = %d want %d\\n", name, got, want); g_fail++; }
    else g_pass++;
}
static void check_cr(const char* name, uint32_t cr, int nib, int shift) {
    int got = (cr >> shift) & 0xF;
    /* only LT/GT/EQ (top 3 bits of the nibble); SO passthrough not asserted */
    if ((got & 0xE) != (nib & 0xE)) {
        printf("FAIL %s: CR nibble@%d = %X want %X\\n", name, shift, got, nib); g_fail++;
    } else g_pass++;
}
static void check_vr(const char* name, const uint8_t* got, const uint8_t* want) {
    if (memcmp(got, want, 16) != 0) {
        printf("FAIL %s: vr =", name);
        for (int i = 0; i < 16; i++) printf(" %02X", got[i]);
        printf(" want");
        for (int i = 0; i < 16; i++) printf(" %02X", want[i]);
        printf("\\n");
        g_fail++;
    } else g_pass++;
}
static void check_mem(const char* name, uint64_t addr, const uint8_t* got, const uint8_t* want, int n) {
    for (int i = 0; i < n; i++) {
        if (got[i] != want[i]) {
            printf("FAIL %s: mem[0x%llX] byte %d = 0x%02X want 0x%02X\\n",
                   name, (unsigned long long)addr, i, got[i], want[i]);
            g_fail++;
            return;
        }
    }
    g_pass++;
}
static void check_fpr(const char* name, int reg, uint64_t got, uint64_t want) {
    if (got != want) {
        printf("FAIL %s: f%d raw bits = 0x%016llX want 0x%016llX\\n",
               name, reg, (unsigned long long)got, (unsigned long long)want);
        g_fail++;
    } else g_pass++;
}
/* vm stub over a 64 KB scratch page for the FP update-form load/store cases
 * (RA writeback needs a real access to write RA back after); EAs are masked
 * into it. Widths beyond what these cases need aren't provided -- add as
 * later memory-op tranches need them. */
#include <stdlib.h>   /* MSVC _byteswap_* */
static uint8_t g_vm_stub[65536];
extern "C" { uint8_t* vm_base = g_vm_stub; }
#define VMOFF(a) ((uint32_t)(a) & 0xFFFFu)
/* The lifter's raw (guest byte order) accessors live in its HEADER preamble,
 * which this driver does not include (it has its own memory): the same
 * accessors over the stub, through the same 64 KiB window as vm_read*. */
/* A template, not a statement expression: cl builds this driver on Windows. */
template <class T> static inline T vm_raw_ld_(uint64_t ea) { T v; memcpy(&v, g_vm_stub + VMOFF(ea), sizeof(T)); return v; }
#define VM_RAW_LD(T, ea) vm_raw_ld_<T>(ea)
#define VM_RAW_ST(T, ea, val) do { T _v = (val); memcpy(g_vm_stub + VMOFF(ea), &_v, sizeof(T)); } while (0)
static inline void vm_raw_ld16(void* dst, uint64_t ea) { memcpy(dst, g_vm_stub + VMOFF(ea), 16); }
static inline void vm_raw_st16(uint64_t ea, const void* src) { memcpy(g_vm_stub + VMOFF(ea), src, 16); }
/* Trap guard. A "may_trap" case exists to prove lifted code does NOT fault --
 * e.g. divw by zero must be lowered to a defined result, not a hardware trap.
 * MSVC catches that with SEH. POSIX has no SEH, so arm a signal handler and
 * siglongjmp back: without this the whole run dies on the first bad case and
 * the remaining 1300 checks never report. */
#ifdef _MSC_VER
#  define CONF_TRY     __try {
#  define CONF_EXCEPT  } __except (1) {
#  define CONF_ENDTRY  }
#else
#  include <setjmp.h>
#  include <signal.h>
static sigjmp_buf g_conf_jmp;
static volatile sig_atomic_t g_conf_armed = 0;
static void conf_trap_handler(int sig) {
    (void)sig;
    if (g_conf_armed) { g_conf_armed = 0; siglongjmp(g_conf_jmp, 1); }
    abort();   /* <stdlib.h>, already included */
}
#  define CONF_TRY                                                          \
     { struct sigaction _sa, _ofpe, _osegv, _oill;                          \
       _sa.sa_handler = conf_trap_handler;                                  \
       sigemptyset(&_sa.sa_mask); _sa.sa_flags = 0;                         \
       sigaction(SIGFPE,  &_sa, &_ofpe);                                    \
       sigaction(SIGSEGV, &_sa, &_osegv);                                   \
       sigaction(SIGILL,  &_sa, &_oill);                                    \
       g_conf_armed = 1;                                                    \
       if (sigsetjmp(g_conf_jmp, 1) == 0) {
#  define CONF_EXCEPT  } else {
#  define CONF_ENDTRY                                                       \
       }                                                                    \
       g_conf_armed = 0;                                                    \
       sigaction(SIGFPE,  &_ofpe,  0);                                      \
       sigaction(SIGSEGV, &_osegv, 0);                                      \
       sigaction(SIGILL,  &_oill,  0); }
#endif
/* _byteswap_* are MSVC intrinsics; this driver is built with plain cl on
 * Windows and with clang/gcc everywhere else, so pick per compiler. */
#ifdef _MSC_VER
#  define CONF_BSWAP32 _byteswap_ulong
#  define CONF_BSWAP64 _byteswap_uint64
#else
#  define CONF_BSWAP32 __builtin_bswap32
#  define CONF_BSWAP64 __builtin_bswap64
#endif
extern "C" uint32_t vm_read32(uint64_t a) { uint32_t v; memcpy(&v, g_vm_stub + VMOFF(a), 4); return CONF_BSWAP32(v); }
extern "C" void vm_write32(uint64_t a, uint32_t v) { v = CONF_BSWAP32(v); memcpy(g_vm_stub + VMOFF(a), &v, 4); }
extern "C" uint64_t vm_read64(uint64_t a) { uint64_t v; memcpy(&v, g_vm_stub + VMOFF(a), 8); return CONF_BSWAP64(v); }
extern "C" void vm_write64(uint64_t a, uint64_t v) { v = CONF_BSWAP64(v); memcpy(g_vm_stub + VMOFF(a), &v, 8); }
/* The rest of what the header preamble (not included here) gives lifted code:
 * the reservation macro, the store-conditional CAS over the stub, and a fixed
 * time base so mftb and friends have a value to check. */
#ifndef PPU_RESV_ADDR
#define PPU_RESV_ADDR(c) (*(volatile uint64_t*)&(c)->reserve_addr)
#endif
extern "C" int ppu_stwcx32(uint64_t a, uint32_t expected, uint32_t val) {
    if (vm_read32(a) != expected) return 0;
    vm_write32(a, val); return 1;
}
extern "C" int ppu_stdcx64(uint64_t a, uint64_t expected, uint64_t val) {
    if (vm_read64(a) != expected) return 0;
    vm_write64(a, val); return 1;
}
extern "C" uint64_t ppu_timebase_now(void) { return 0x0123456789ABCDEFULL; }
""")
    out.append("int main(void) {")
    out.append("    ppu_context* ctx = &g_ctx;")
    n_encoding_skipped = 0
    for i, c in enumerate(CASES):
        insn = ppu_disasm.decode(c["word"], 0x10000 + i * 4)
        exp_mn = c["name"].split()[0].rstrip(".")
        got_mn = insn.mnemonic.rstrip(".")
        if got_mn != exp_mn:
            print(f"ENCODING mismatch for {c['name']!r}: decoded as "
                  f"{insn.mnemonic} {insn.operands} (word {c['word']:#010x}) -- case skipped")
            n_encoding_skipped += 1
            continue
        code = lifter._translate(insn, dummy)
        if code.startswith("/*"):
            print(f"UNHANDLED by lifter: {c['name']!r} -> {code[:60]} -- case skipped")
            n_encoding_skipped += 1
            continue
        nm = c["name"].replace('"', "'")
        out.append(f'    {{ /* case {i}: {nm} | {insn.mnemonic} {insn.operands} */')
        out.append("      memset(ctx, 0, sizeof(*ctx));")
        if c["in_mem"] or c["exp_mem"]:
            out.append("      memset(g_vm_stub, 0, sizeof(g_vm_stub));")
        for reg, val in c["in_regs"].items():
            out.append(f"      ctx->gpr[{reg}] = 0x{val:016X}ULL;")
        if c["in_ca"]:
            out.append("      ctx->xer |= (1u << 29);")
        for addr, blob in c["in_mem"].items():
            byts = ", ".join(f"0x{b:02X}" for b in blob)
            out.append(f"      {{ static const uint8_t _m[{len(blob)}] = {{ {byts} }}; "
                       f"memcpy(g_vm_stub + VMOFF(0x{addr:X}), _m, {len(blob)}); }}")
        for reg, bits in c["in_fpr"].items():
            out.append(f"      {{ uint64_t _b = 0x{bits:016X}ULL; memcpy(&ctx->fpr[{reg}], &_b, 8); }}")
        body = [f"        {code}"]
        for reg, val, mask in c["expects"]:
            body.append(f'        check_reg("{nm}", {reg}, ctx->gpr[{reg}], '
                        f"0x{val:016X}ULL, 0x{mask:016X}ULL);")
        for addr, blob in c["exp_mem"].items():
            byts = ", ".join(f"0x{b:02X}" for b in blob)
            body.append(f'        {{ static const uint8_t _want[{len(blob)}] = {{ {byts} }}; '
                        f'check_mem("{nm}", 0x{addr:X}ULL, g_vm_stub + VMOFF(0x{addr:X}), _want, {len(blob)}); }}')
        for reg, bits in c["exp_fpr"]:
            body.append(f'        {{ uint64_t _got; memcpy(&_got, &ctx->fpr[{reg}], 8); '
                        f'check_fpr("{nm}", {reg}, _got, 0x{bits:016X}ULL); }}')
        if c["exp_ca"] is not None:
            body.append(f'        check_ca("{nm}", ctx->xer, {int(bool(c["exp_ca"]))});')
        if c["exp_cr"] is not None:
            nib, shift = c["exp_cr"]
            body.append(f'        check_cr("{nm}", ctx->cr, {nib}, {shift});')
        if c["may_trap"]:
            out.append("      CONF_TRY")
            out.extend(body)
            out.append("        g_pass++;")
            out.append("      CONF_EXCEPT")
            out.append(f'        printf("FAIL {nm}: HOST TRAP (div?) -- lifted code must not fault\\n");')
            out.append("        g_fail++;")
            out.append("      CONF_ENDTRY")
        else:
            out.extend(body)
        out.append("    }")

    for i, c in enumerate(VCASES):
        insn = ppu_disasm.decode(c["word"], 0x20000 + i * 4)
        exp_mn = c["name"].split()[0]
        if insn.mnemonic != exp_mn:
            print(f"ENCODING mismatch for {c['name']!r}: decoded as "
                  f"{insn.mnemonic} {insn.operands} (word {c['word']:#010x}) -- case skipped")
            n_encoding_skipped += 1
            continue
        code = lifter._translate(insn, dummy)
        if code.startswith("/*"):
            print(f"UNHANDLED by lifter: {c['name']!r} -> {code[:60]} -- case skipped")
            n_encoding_skipped += 1
            continue
        nm = c["name"].replace('"', "'")
        vb_hex = ", ".join(f"0x{b:02X}" for b in c["vb_bytes"])
        want_hex = ", ".join(f"0x{b:02X}" for b in c["exp_bytes"])
        out.append(f'    {{ /* vcase {i}: {nm} | {insn.mnemonic} {insn.operands} */')
        out.append("      memset(ctx, 0, sizeof(*ctx));")
        out.append(f"      {{ uint8_t _vb[16] = {{ {vb_hex} }}; "
                    f"memcpy(&ctx->vr[{c['vb_reg']}], _vb, 16); }}")
        if c.get("va_reg") is not None:
            va_hex = ", ".join(f"0x{b:02X}" for b in c["va_bytes"])
            out.append(f"      {{ uint8_t _va[16] = {{ {va_hex} }}; "
                        f"memcpy(&ctx->vr[{c['va_reg']}], _va, 16); }}")
        if c.get("vc_reg") is not None:
            vc_hex = ", ".join(f"0x{b:02X}" for b in c["vc_bytes"])
            out.append(f"      {{ uint8_t _vc[16] = {{ {vc_hex} }}; "
                        f"memcpy(&ctx->vr[{c['vc_reg']}], _vc, 16); }}")
        out.append(f"      {code}")
        out.append(f"      {{ uint8_t _want[16] = {{ {want_hex} }}; "
                    f'check_vr("{nm}", (const uint8_t*)&ctx->vr[{c["vd_reg"]}], _want); }}')
        out.append("    }")

    # AltiVec element loads/stores: every byte offset exercises lane selection
    # and natural alignment, including RA=0 with a deliberately nonzero r0.
    # Loads leave the other lanes undefined, so compare only the selected bytes.
    n_vector_memory = 0
    for stem, load_xo, store_xo, width in (("b", 7, 135, 1),
                                         ("h", 39, 167, 2),
                                         ("w", 71, 199, 4)):
        for ra in (0, 3):
            for offset in range(16):
                ea = 0x220 + offset
                lane = offset - (offset % width)
                for load in (True, False):
                    mn = ("lve" if load else "stve") + stem + "x"
                    insn = ppu_disasm.decode(xo_form(load_xo if load else store_xo,
                                                    2, ra, 4), 0x30000)
                    assert insn.mnemonic == mn, (mn, insn)
                    code = lifter._translate(insn, dummy)
                    assert not code.startswith("/*"), code
                    nm = f"{mn} RA={ra} offset={offset}"
                    out.append("    { memset(ctx, 0, sizeof(*ctx));")
                    out.append("      memset(g_vm_stub, 0xCC, sizeof(g_vm_stub));")
                    out.append("      for (int k=0; k<16; ++k) { "
                               "((uint8_t*)&ctx->vr[2])[k] = (uint8_t)(0x10+k); "
                               "g_vm_stub[0x220+k] = (uint8_t)(0xA0+k); }")
                    out.append(f"      ctx->gpr[0]=0x1000; ctx->gpr[3]=0x200; "
                               f"ctx->gpr[4]={ea if ra == 0 else ea-0x200};")
                    out.append(f"      {code}")
                    if load:
                        want = ",".join(str(0xA0+lane+k) for k in range(width))
                        out.append(f"      const uint8_t want[] = {{{want}}};")
                        check = f"memcmp((uint8_t*)&ctx->vr[2]+{lane}, want, {width}) == 0"
                    else:
                        want = [0xA0+k for k in range(16)]
                        want[lane:lane+width] = [0x10+lane+k for k in range(width)]
                        out.append("      const uint8_t want[] = {" +
                                   ",".join(str(x) for x in want) + "};")
                        check = ("memcmp(g_vm_stub+0x220, want, 16) == 0 && "
                                 "g_vm_stub[0x21F] == 0xCC && g_vm_stub[0x230] == 0xCC")
                    out.append(f'      if ({check}) ++g_pass; else {{ '
                               f'printf("FAIL {nm}: wrong element or address\\n"); ++g_fail; }} }}')
                    n_vector_memory += 1

    n_encoding_skipped += emit_xcases(out, lifter, dummy)

    out.append("""
    printf("\\n[ppu-conformance] %d checks passed, %d FAILED, %d skipped\\n",
           g_pass, g_fail, g_skip);
    return g_fail ? 1 : 0;
}
""")
    text = "\n".join(out)
    with open(path, "w") as f:
        f.write(text)
    n_total = len(CASES) + len(VCASES) + n_vector_memory + len(XCASES)
    print(f"wrote {path}: {n_total - n_encoding_skipped} cases "
          f"({n_encoding_skipped} skipped at generation)")

    # A case whose lifted code starts with a comment is dropped above with a
    # note on stdout, which is how a barrier that went back to being a no-op
    # would leave this suite green: nothing would fail, there would just be
    # five fewer cases and a line nobody reads. So say out loud how many
    # fences reached the driver, and make it an error if any is missing.
    n_fences = text.count("PPU_FENCE(seq_cst)") + text.count("PPU_FENCE(acq_rel)") \
             + text.count("PPU_FENCE(release)") + text.count("PPU_FENCE(acquire)")
    want_fences = len(BARRIERS)
    print(f"  memory barriers lowered to fences in the driver: {n_fences}")
    if n_fences < want_fences:
        print(f"FAIL barriers: {n_fences} fences in the generated driver, "
              f"want {want_fences} -- a barrier lifted back to a no-op is "
              f"dropped from this file without failing anything")
        return False
    return True

# ---------------------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--emit", action="store_true", help="only write the C file")
    args = ap.parse_args()

    decode_ok = check_decode_and_lift()
    decode_ok = check_barrier_lowering() and decode_ok

    os.makedirs(os.path.join(ROOT, "scratch"), exist_ok=True)
    cpath = os.path.join(ROOT, "scratch", "ppu_conformance.cpp")   # preamble is C++ (extern "C")
    epath = os.path.join(ROOT, "scratch", "ppu_conformance.exe"
                         if os.name == "nt" else "ppu_conformance")
    decode_ok = emit_c(cpath) and decode_ok
    if args.emit:
        sys.exit(0 if decode_ok else 1)

    log = os.path.join(ROOT, "scratch", "ppu_conformance.log")

    # The generated driver has to be COMPILED AND RUN to be worth anything:
    # decoding and lifting alone never executes a single lifted statement, and
    # for a long time a missing compiler silently reduced this suite to that.
    # On Windows cl is usually not on PATH, so self-launch vcvars; everywhere
    # else use the system compiler directly, so CI runs the same 1300+ checks
    # on macOS and Linux rather than only on a developer's Windows box.
    if os.name == "nt":
        # Located rather than hardcoded: a literal version here silently reduced
        # this suite to compiling nothing on any machine with a different Visual
        # Studio installed, which is exactly the green-tick-meaning-nothing this
        # file's own comments warn about.
        from msvc_env import find_vcvars
        vcvars = find_vcvars() or ""
        bat = os.path.join(ROOT, "scratch", "ppu_conformance_run.bat")
        with open(bat, "w") as f:
            f.write("@echo off\n")
            f.write(f'call "{vcvars}" >nul 2>nul\n')
            f.write(f'cd /d "{ROOT}"\n')
            f.write(f'cl /nologo /O1 /W3 /I runtime\\ppu /Fe:"{epath}" "{cpath}" > "{log}" 2>&1\n')
            f.write("if errorlevel 1 exit /b 2\n")
            f.write(f'"{epath}" >> "{log}" 2>&1\n')
        rc = subprocess.run(["cmd", "/c", bat], cwd=ROOT).returncode
    else:
        cxx = (os.environ.get("CXX") or shutil.which("c++")
               or shutil.which("clang++") or shutil.which("g++"))
        if not cxx:
            rc = 2
            with open(log, "w") as f:
                f.write("no C++ compiler found (set CXX)\n")
        else:
            with open(log, "w") as f:
                cp = subprocess.run([cxx, "-std=c++17", "-O1", "-w",
                                     "-I", os.path.join("runtime", "ppu"),
                                     "-o", epath, cpath],
                                    cwd=ROOT, stdout=f, stderr=subprocess.STDOUT)
            if cp.returncode != 0:
                rc = 2
            else:
                with open(log, "a") as f:
                    rc = subprocess.run([epath], cwd=ROOT, stdout=f,
                                        stderr=subprocess.STDOUT).returncode
    tail = open(log).read() if os.path.exists(log) else ""
    fails = [ln for ln in tail.splitlines() if ln.startswith("FAIL")]
    for ln in fails[:40]:
        print(ln)
    if len(fails) > 40:
        print(f"... and {len(fails) - 40} more failures")
    for ln in tail.splitlines():
        if "[ppu-conformance]" in ln or "error C" in ln or "error:" in ln:
            print(ln)
    if rc == 2:
        # Distinguish "no compiler on PATH" from "the generated code does not
        # compile". Both used to print the same COMPILE FAILED, so a run without
        # a developer prompt looked like an environment hiccup -- and it silently
        # skipped the half of this test that RUNS the lifted code. Fifteen real
        # VMX conformance failures hid behind that for as long as it took someone
        # to run it from a vcvars shell.
        no_compiler = ("is not recognized as an internal or external command" in tail
                       or "no C++ compiler found" in tail)
        if no_compiler:
            print("SKIPPED: no C++ compiler available -- the generated code was",
                  "NOT compiled or run, so the conformance checks above did not",
                  "execute. Install a compiler (or run from a Visual Studio",
                  "developer prompt) for real coverage.")
            # Under CI a skip is a FALSE GREEN: the whole point of the run is to
            # execute the lifted code, and a tick that means "compiled nothing"
            # is worse than a red one. Locally, staying quiet is reasonable.
            if os.environ.get("CI"):
                print("...and this is CI, where skipping the only test that runs",
                      "lifted code is a failure, not a pass.")
                sys.exit(1)
            sys.exit(0 if decode_ok else 1)
        print("COMPILE FAILED (the lifted C is broken) -- see", log)
    sys.exit(0 if (rc == 0 and decode_ok) else 1)

if __name__ == "__main__":
    main()
