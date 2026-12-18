#!/usr/bin/env python3
"""The complete Cell SPU instruction set (SPU ISA v1.2 plus the Cell BE double-precision
compare/test additions dfceq/dfcmeq/dfcgt/dfcmgt/dftsv), written down independently of the
decoder tables in spu_disasm.py / spu_interp_tables.inc, so the two can be checked against it.

ISA[mnemonic] = (format, opcode)
  format  opcode width  field layout (bit 0 = MSB)
  RRR     4             op | RT(dest) | RB | RA | RC
  RR      11            op | RB | RA | RT
  RI7     11            op | I7 | RA | RT
  RI8     10            op | I8 | RA | RT
  RI10    8             op | I10 | RA | RT
  RI16    9             op | I16 | RT
  RI18    7             op | I18 | RT
Channel ops (rdch/rchcnt/wrch) are RR with the channel number in the RA field; stop has a
14-bit signal code in the low bits; mfspr/mtspr carry the SPR number in RA; dftsv carries
its I7 class mask in the RB field (RR opcode).

Used by tools/test_spu_interp_isa.py.
"""

ISA = {
    # ---- memory load/store (section 2) ----
    "lqd": ("RI10", 0x34), "lqx": ("RR", 0x1C4), "lqa": ("RI16", 0x061), "lqr": ("RI16", 0x067),
    "stqd": ("RI10", 0x24), "stqx": ("RR", 0x144), "stqa": ("RI16", 0x041), "stqr": ("RI16", 0x047),
    "cbd": ("RI7", 0x1F4), "cbx": ("RR", 0x1D4), "chd": ("RI7", 0x1F5), "chx": ("RR", 0x1D5),
    "cwd": ("RI7", 0x1F6), "cwx": ("RR", 0x1D6), "cdd": ("RI7", 0x1F7), "cdx": ("RR", 0x1D7),
    # ---- constant formation (section 3) ----
    "ilh": ("RI16", 0x083), "ilhu": ("RI16", 0x082), "il": ("RI16", 0x081), "ila": ("RI18", 0x21),
    "iohl": ("RI16", 0x0C1), "fsmbi": ("RI16", 0x065),
    # ---- integer and logical (section 5) ----
    "ah": ("RR", 0x0C8), "ahi": ("RI10", 0x1D), "a": ("RR", 0x0C0), "ai": ("RI10", 0x1C),
    "sfh": ("RR", 0x048), "sfhi": ("RI10", 0x0D), "sf": ("RR", 0x040), "sfi": ("RI10", 0x0C),
    "addx": ("RR", 0x340), "cg": ("RR", 0x0C2), "cgx": ("RR", 0x342), "sfx": ("RR", 0x341),
    "bg": ("RR", 0x042), "bgx": ("RR", 0x343),
    "mpy": ("RR", 0x3C4), "mpyu": ("RR", 0x3CC), "mpyi": ("RI10", 0x74), "mpyui": ("RI10", 0x75),
    "mpya": ("RRR", 0xC), "mpyh": ("RR", 0x3C5), "mpys": ("RR", 0x3C7), "mpyhh": ("RR", 0x3C6),
    "mpyhha": ("RR", 0x346), "mpyhhu": ("RR", 0x3CE), "mpyhhau": ("RR", 0x34E),
    "clz": ("RR", 0x2A5), "cntb": ("RR", 0x2B4), "fsmb": ("RR", 0x1B6), "fsmh": ("RR", 0x1B5),
    "fsm": ("RR", 0x1B4), "gbb": ("RR", 0x1B2), "gbh": ("RR", 0x1B1), "gb": ("RR", 0x1B0),
    "avgb": ("RR", 0x0D3), "absdb": ("RR", 0x053), "sumb": ("RR", 0x253),
    "xsbh": ("RR", 0x2B6), "xshw": ("RR", 0x2AE), "xswd": ("RR", 0x2A6),
    "and": ("RR", 0x0C1), "andc": ("RR", 0x2C1), "andbi": ("RI10", 0x16), "andhi": ("RI10", 0x15),
    "andi": ("RI10", 0x14), "or": ("RR", 0x041), "orc": ("RR", 0x2C9), "orbi": ("RI10", 0x06),
    "orhi": ("RI10", 0x05), "ori": ("RI10", 0x04), "orx": ("RR", 0x1F0),
    "xor": ("RR", 0x241), "xorbi": ("RI10", 0x46), "xorhi": ("RI10", 0x45), "xori": ("RI10", 0x44),
    "nand": ("RR", 0x0C9), "nor": ("RR", 0x049), "eqv": ("RR", 0x249),
    "selb": ("RRR", 0x8), "shufb": ("RRR", 0xB),
    # ---- shift and rotate (section 6) ----
    "shlh": ("RR", 0x05F), "shlhi": ("RI7", 0x07F), "shl": ("RR", 0x05B), "shli": ("RI7", 0x07B),
    "shlqbi": ("RR", 0x1DB), "shlqbii": ("RI7", 0x1FB), "shlqby": ("RR", 0x1DF),
    "shlqbyi": ("RI7", 0x1FF), "shlqbybi": ("RR", 0x1CF),
    "roth": ("RR", 0x05C), "rothi": ("RI7", 0x07C), "rot": ("RR", 0x058), "roti": ("RI7", 0x078),
    "rotqby": ("RR", 0x1DC), "rotqbyi": ("RI7", 0x1FC), "rotqbybi": ("RR", 0x1CC),
    "rotqbi": ("RR", 0x1D8), "rotqbii": ("RI7", 0x1F8),
    "rothm": ("RR", 0x05D), "rothmi": ("RI7", 0x07D), "rotm": ("RR", 0x059), "rotmi": ("RI7", 0x079),
    "rotqmby": ("RR", 0x1DD), "rotqmbyi": ("RI7", 0x1FD), "rotqmbybi": ("RR", 0x1CD),
    "rotqmbi": ("RR", 0x1D9), "rotqmbii": ("RI7", 0x1F9),
    "rotmah": ("RR", 0x05E), "rotmahi": ("RI7", 0x07E), "rotma": ("RR", 0x05A), "rotmai": ("RI7", 0x07A),
    # ---- compare, branch and halt (section 7) ----
    "heq": ("RR", 0x3D8), "heqi": ("RI10", 0x7F), "hgt": ("RR", 0x258), "hgti": ("RI10", 0x4F),
    "hlgt": ("RR", 0x2D8), "hlgti": ("RI10", 0x5F),
    "ceqb": ("RR", 0x3D0), "ceqbi": ("RI10", 0x7E), "ceqh": ("RR", 0x3C8), "ceqhi": ("RI10", 0x7D),
    "ceq": ("RR", 0x3C0), "ceqi": ("RI10", 0x7C),
    "cgtb": ("RR", 0x250), "cgtbi": ("RI10", 0x4E), "cgth": ("RR", 0x248), "cgthi": ("RI10", 0x4D),
    "cgt": ("RR", 0x240), "cgti": ("RI10", 0x4C),
    "clgtb": ("RR", 0x2D0), "clgtbi": ("RI10", 0x5E), "clgth": ("RR", 0x2C8), "clgthi": ("RI10", 0x5D),
    "clgt": ("RR", 0x2C0), "clgti": ("RI10", 0x5C),
    "br": ("RI16", 0x064), "bra": ("RI16", 0x060), "brsl": ("RI16", 0x066), "brasl": ("RI16", 0x062),
    "bi": ("RR", 0x1A8), "iret": ("RR", 0x1AA), "bisled": ("RR", 0x1AB), "bisl": ("RR", 0x1A9),
    "brnz": ("RI16", 0x042), "brz": ("RI16", 0x040), "brhnz": ("RI16", 0x046), "brhz": ("RI16", 0x044),
    "biz": ("RR", 0x128), "binz": ("RR", 0x129), "bihz": ("RR", 0x12A), "bihnz": ("RR", 0x12B),
    # ---- hint for branch (section 8) ----
    "hbr": ("RR", 0x1AC), "hbra": ("RI18", 0x08), "hbrr": ("RI18", 0x09),
    # ---- floating point (section 9) ----
    "fa": ("RR", 0x2C4), "dfa": ("RR", 0x2CC), "fs": ("RR", 0x2C5), "dfs": ("RR", 0x2CD),
    "fm": ("RR", 0x2C6), "dfm": ("RR", 0x2CE), "fma": ("RRR", 0xE), "dfma": ("RR", 0x35C),
    "fnms": ("RRR", 0xD), "dfnms": ("RR", 0x35E), "fms": ("RRR", 0xF), "dfms": ("RR", 0x35D),
    "dfnma": ("RR", 0x35F), "frest": ("RR", 0x1B8), "frsqest": ("RR", 0x1B9), "fi": ("RR", 0x3D4),
    "csflt": ("RI8", 0x1DA), "cflts": ("RI8", 0x1D8), "cuflt": ("RI8", 0x1DB), "cfltu": ("RI8", 0x1D9),
    "frds": ("RR", 0x3B9), "fesd": ("RR", 0x3B8),
    "dfceq": ("RR", 0x3C3), "dfcmeq": ("RR", 0x3CB), "dfcgt": ("RR", 0x2C3), "dfcmgt": ("RR", 0x2CB),
    "dftsv": ("RR", 0x3BF),
    "fceq": ("RR", 0x3C2), "fcmeq": ("RR", 0x3CA), "fcgt": ("RR", 0x2C2), "fcmgt": ("RR", 0x2CA),
    "fscrwr": ("RR", 0x3BA), "fscrrd": ("RR", 0x398),
    # ---- control (section 10) ----
    "stop": ("RR", 0x000), "stopd": ("RR", 0x140), "lnop": ("RR", 0x001), "nop": ("RR", 0x201),
    "sync": ("RR", 0x002), "dsync": ("RR", 0x003), "mfspr": ("RR", 0x00C), "mtspr": ("RR", 0x10C),
    # ---- channel (section 11) ----
    "rdch": ("RR", 0x00D), "rchcnt": ("RR", 0x00F), "wrch": ("RR", 0x10D),
}

SHIFT = {"RRR": 28, "RR": 21, "RI7": 21, "RI8": 22, "RI10": 24, "RI16": 23, "RI18": 25}
IMM_BITS = {"RI7": 7, "RI8": 8, "RI10": 10, "RI16": 16, "RI18": 18}


def encode(mn, rt=0, ra=0, rb=0, rc=0, imm=0):
    """Encode one instruction. For RRR, rt is the destination (bits 4-10) and rc the 3rd source."""
    fmt, op = ISA[mn]
    w = op << SHIFT[fmt]
    if fmt == "RRR":
        return w | (rt & 0x7F) << 21 | (rb & 0x7F) << 14 | (ra & 0x7F) << 7 | (rc & 0x7F)
    if fmt == "RR":
        return w | (rb & 0x7F) << 14 | (ra & 0x7F) << 7 | (rt & 0x7F)
    if fmt in ("RI7", "RI8", "RI10"):
        return w | (imm & ((1 << IMM_BITS[fmt]) - 1)) << 14 | (ra & 0x7F) << 7 | (rt & 0x7F)
    return w | (imm & ((1 << IMM_BITS[fmt]) - 1)) << 7 | (rt & 0x7F)
