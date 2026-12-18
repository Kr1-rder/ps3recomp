#!/usr/bin/env python3
"""Find the MSVC toolchain environment, without hardcoding a Visual Studio version.

clang-cl needs the MSVC headers and import libraries, which only exist in the
environment vcvars64.bat sets up. In CI a GitHub action does that before anything
runs; locally nothing does, so every tool that shells out to a compiler has to
arrange it. Doing that by writing a literal path into each tool is how
test_ppu_lift.py ended up pointing at "Visual Studio\\18\\Community" -- a version
that is not installed on the machine this is being written on, which silently
reduced a 1300-case conformance suite to compiling nothing.

    from msvc_env import environ, find_vcvars
    subprocess.run(cmd, env=environ())        # MSVC set up on Windows, os.environ elsewhere

Both are no-ops off Windows, so callers need no platform branch of their own.
"""
import glob
import os
import subprocess
import sys
import tempfile

_CACHED = None


def _oem_codepage():
    """The console (OEM) code page cmd.exe writes `set` output in, or None."""
    if os.name != "nt":
        return None
    try:
        import ctypes
        cp = ctypes.windll.kernel32.GetOEMCP()
        return "cp%d" % cp if cp else None
    except (ImportError, AttributeError, OSError):
        return None


def decode_output(data, oem=None):
    """Decode bytes printed by cmd.exe (vcvars + `set`) into str, never raising.

    cmd writes in the console's OEM code page (cp437/cp850/cp1252...), not
    UTF-8 and not the ANSI code page Python's text=True uses, so a user name
    or install path with a non-ASCII letter made the old text=True decode
    either raise UnicodeDecodeError (which subprocess does not catch, so the
    whole tool crashed) or mangle the variable. Order: strict UTF-8 (what
    a `chcp 65001` console prints, and plain ASCII), then the OEM code page
    (`oem` if given, else GetOEMCP), then the locale's preferred encoding,
    then mbcs, and finally UTF-8 with errors='replace' so a single bad byte
    costs one character rather than the whole environment.
    """
    if isinstance(data, str):
        return data
    if oem is None:
        oem = _oem_codepage()
    import locale
    candidates = ["utf-8", oem, locale.getpreferredencoding(False), "mbcs"]
    seen = set()
    for enc in candidates:
        if not enc or enc.lower() in seen:
            continue
        seen.add(enc.lower())
        try:
            return data.decode(enc)
        except (LookupError, UnicodeDecodeError):
            continue   # unknown codec (mbcs off Windows) or not this encoding
    return data.decode("utf-8", errors="replace")


def parse_set_output(text, env=None):
    """Fold `set` output (NAME=value lines) into env (a new dict if None)."""
    env = {} if env is None else env
    for line in text.splitlines():
        key, sep, value = line.partition("=")
        if sep and key:
            env[key] = value
    return env


def find_vcvars():
    """Path to vcvars64.bat, newest install first, or None."""
    if os.name != "nt":
        return None
    roots = [
        os.environ.get("ProgramFiles", r"C:\Program Files"),
        os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)"),
    ]
    hits = []
    for root in roots:
        hits += glob.glob(os.path.join(
            root, "Microsoft Visual Studio", "*", "*",
            "VC", "Auxiliary", "Build", "vcvars64.bat"))
    # Newest version, then edition, by plain reverse sort: "2022" > "2019", and
    # within a year "Enterprise" > "Community". Any of them can compile this.
    return sorted(hits, reverse=True)[0] if hits else None


def environ():
    """os.environ with the MSVC toolchain added on Windows.

    Result is cached: starting a cmd.exe and running vcvars costs about a second,
    and a gate run does this for every port.
    """
    global _CACHED
    if os.name != "nt":
        return dict(os.environ)
    if _CACHED is not None:
        return dict(_CACHED)

    env = dict(os.environ)
    vcvars = find_vcvars()
    if vcvars:
        # Ask cmd to apply vcvars and then print the resulting environment, which
        # is the only reliable way to get at it -- the batch file sets dozens of
        # variables and the list changes between releases.
        #
        # Via a temp .bat rather than an argument: vcvars lives under "Program
        # Files", and Python quotes a Windows argument containing spaces with
        # backslash-escaped quotes, which cmd does not understand -- `call` then
        # fails with "The system cannot find the path specified" and the whole
        # environment silently comes back unmodified. The same .bat trick is why
        # test_ppu_lift.py and test_milestone.py invoke compilers the way they do.
        bat = None
        try:
            fd, bat = tempfile.mkstemp(suffix=".bat", prefix="ps3_msvc_")
            with os.fdopen(fd, "w") as f:
                f.write("@echo off\n")
                f.write('call "%s" >nul 2>&1\n' % vcvars)
                f.write("set\n")
            # Bytes, decoded by decode_output: cmd prints in the OEM code
            # page, which text=True would decode with the ANSI one.
            raw = subprocess.run(["cmd", "/c", bat], capture_output=True,
                                 timeout=120).stdout
            parse_set_output(decode_output(raw), env)
        except (OSError, subprocess.SubprocessError):
            pass   # fall through to the unmodified environment
        finally:
            if bat:
                try:
                    os.remove(bat)
                except OSError:
                    pass

    # clang-cl ships with LLVM and is usually not on PATH even after vcvars.
    for cand in [os.path.join(os.environ.get("ProgramFiles", r"C:\Program Files"),
                              "LLVM", "bin")]:
        if os.path.isdir(cand) and cand.lower() not in env.get("PATH", "").lower():
            env["PATH"] = cand + os.pathsep + env.get("PATH", "")

    _CACHED = env
    return dict(env)


if __name__ == "__main__":
    v = find_vcvars()
    print("vcvars64.bat: %s" % (v or "not found"))
    if os.name == "nt":
        e = environ()
        print("INCLUDE entries: %d" % len(e.get("INCLUDE", "").split(os.pathsep)))
        print("LIB entries:     %d" % len(e.get("LIB", "").split(os.pathsep)))
        import shutil
        print("clang-cl:        %s" % (shutil.which("clang-cl", path=e.get("PATH")) or "not found"))
    sys.exit(0)
