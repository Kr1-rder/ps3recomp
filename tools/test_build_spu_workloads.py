#!/usr/bin/env python3
"""build_spu_workloads.py --images --merge-chunks lifts an image that has no --extra-funcs entry,
and passes both options on for one that has. A synthetic image only; no game data."""
import subprocess
import sys
import tempfile
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))
from wrap_spu_elf import wrap  # noqa: E402

NOP, BI_R0 = 0x40200000, 0x35000000
CODE = b"".join(w.to_bytes(4, "big") for w in (NOP, BI_R0, NOP, BI_R0))

with tempfile.TemporaryDirectory(prefix="build-spu-workloads-") as tmp:
    tmp = Path(tmp)
    (tmp / "images").mkdir()
    for name in ("plain", "extra"):
        (tmp / "images" / f"{name}.elf").write_bytes(wrap(CODE))
    r = subprocess.run([sys.executable, str(TOOLS / "build_spu_workloads.py"), "--images", str(tmp / "images"),
                        "--lifted", str(tmp / "lifted"), "--out", str(tmp / "reg.c"), "--merge-chunks",
                        "--extra-funcs", "extra=0x8"], capture_output=True, text=True)
    if r.returncode:
        print(r.stdout, r.stderr)
        sys.exit("FAIL build_spu_workloads.py --merge-chunks")
    lifted = {n: (tmp / "lifted" / n / "spu_recomp.c").read_text() for n in ("plain", "extra")}
    if "spu_func_00000008(" not in lifted["extra"] or "spu_func_00000008(" in lifted["plain"]:
        sys.exit("FAIL the extra entry is not the one image's")
print("PASS")
