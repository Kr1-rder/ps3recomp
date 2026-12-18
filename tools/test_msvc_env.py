#!/usr/bin/env python3
"""msvc_env: decoding of cmd.exe `set` output, without needing Windows.

vcvars + `set` print in the console's OEM code page. The old code decoded with
text=True (the ANSI code page), so a non-ASCII byte in a user name or path
either crashed the tool with UnicodeDecodeError or mangled the variable. These
feed raw bytes through decode_output/parse_set_output directly.
"""
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import msvc_env  # noqa: E402


class DecodeOutput(unittest.TestCase):
    def test_ascii(self):
        self.assertEqual(msvc_env.decode_output(b"A=1\r\nB=2\r\n"), "A=1\r\nB=2\r\n")

    def test_utf8_first(self):
        raw = "USERPROFILE=C:\\Users\\J\u00f6rg\r\n".encode("utf-8")
        self.assertEqual(msvc_env.decode_output(raw, oem="cp850"),
                         "USERPROFILE=C:\\Users\\J\u00f6rg\r\n")

    def test_oem_codepage(self):
        # cp850 0x94 is o-umlaut; 0x94 alone is not valid UTF-8.
        raw = "USERPROFILE=C:\\Users\\J\u00f6rg\r\n".encode("cp850")
        self.assertNotEqual(raw, raw.decode("latin-1").encode("utf-8"))
        self.assertEqual(msvc_env.decode_output(raw, oem="cp850"),
                         "USERPROFILE=C:\\Users\\J\u00f6rg\r\n")

    def test_oem_cp437_box_drawing(self):
        # C4 C4 is not valid UTF-8, so the OEM page decides. (Some OEM pairs,
        # e.g. C4 B3, ARE valid UTF-8 and decode as such -- UTF-8 is tried
        # first on purpose, since chcp 65001 consoles and ASCII are the norm.)
        raw = "X=\u2500\u2500\r\n".encode("cp437")
        self.assertEqual(msvc_env.decode_output(raw, oem="cp437"), "X=\u2500\u2500\r\n")

    def test_unknown_oem_codec_never_raises(self):
        raw = b"PATH=C:\\a\xff\xfe\\b\r\n"
        out = msvc_env.decode_output(raw, oem="cp-does-not-exist")
        self.assertTrue(out.startswith("PATH=C:\\a"))
        self.assertTrue(out.rstrip().endswith("\\b"))

    def test_str_passthrough(self):
        self.assertEqual(msvc_env.decode_output("already"), "already")

    def test_parse_set_output(self):
        raw = "INCLUDE=C:\\VS\\inc;C:\\K\u00e9t\r\nweird line\r\n=C:=C:\\\r\nE=a=b\r\n".encode("cp850")
        env = msvc_env.parse_set_output(msvc_env.decode_output(raw, oem="cp850"), {"KEEP": "1"})
        self.assertEqual(env["INCLUDE"], "C:\\VS\\inc;C:\\K\u00e9t")
        self.assertEqual(env["E"], "a=b")
        self.assertEqual(env["KEEP"], "1")
        self.assertNotIn("weird line", env)
        self.assertNotIn("", env)

    def test_off_windows_noop(self):
        if os.name == "nt":
            self.skipTest("Windows")
        self.assertIsNone(msvc_env.find_vcvars())
        self.assertIsNone(msvc_env._oem_codepage())
        self.assertEqual(msvc_env.environ(), dict(os.environ))


if __name__ == "__main__":
    unittest.main()
