#!/usr/bin/env python3
"""The settings menu over the picture (libs/system/sys_menu.c): value cycling, scrolling, the INI text read and
written as ps3_settings reads and writes it, the hotkey and the keys while it is open, live settings applied and
next-start ones only written, the file written on close with its other lines kept, and the pad gated until what was
held is let go. Builds and runs libs/system/tests/test_sys_menu.c."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile


if sys.platform == "win32":
    print("SKIP: the settings menu fixture requires a POSIX C toolchain")
    raise SystemExit(0)

root = Path(__file__).resolve().parents[1]
with tempfile.TemporaryDirectory(prefix="sys-menu-") as temporary:
    binary = Path(temporary) / "test_sys_menu"
    subprocess.run([
        os.environ.get("CC", "cc"), "-std=gnu17", "-O1", "-Wall", "-I" + str(root / "include"),
        str(root / "libs/system/tests/test_sys_menu.c"), "-o", str(binary),
    ], check=True, timeout=60, cwd=temporary)
    result = subprocess.run([str(binary)], timeout=30, cwd=temporary, capture_output=True, text=True)
    print(result.stdout.strip())
    if result.returncode != 0 or "test_sys_menu: ok" not in result.stdout:
        print(result.stderr.strip())
        raise SystemExit("test_sys_menu failed (exit %d)" % result.returncode)
