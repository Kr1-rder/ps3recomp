#!/usr/bin/env python3
"""A batch's draws share a kept block's lit copy only when it would be the same one
(libs/video/rsx_lit_share.h, libs/video/tests/test_rsx_lit_share.c)."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
if os.name == 'nt':
    print('SKIP: builds with a POSIX cc')
    raise SystemExit(0)
with tempfile.TemporaryDirectory(prefix='rsx-lit-share-') as tmp:
    binary = Path(tmp) / 'test'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu17', '-O2', '-Wall', '-Wextra', '-Werror',
                    '-I' + str(root / 'libs/video'),
                    str(root / 'libs/video/tests/test_rsx_lit_share.c'),
                    '-o', str(binary)], check=True)
    result = subprocess.run([str(binary)], timeout=60, capture_output=True, text=True)
    print(result.stdout.strip())
    if result.returncode:
        raise SystemExit('test_rsx_lit_share failed')
