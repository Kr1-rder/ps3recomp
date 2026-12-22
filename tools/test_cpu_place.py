#!/usr/bin/env python3
"""The fast cores of a hybrid CPU are told from the rest, and a CPU with one kind is left alone
(runtime/platform/cpu_place.c, runtime/platform/tests/test_cpu_place.c)."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
if os.name == 'nt':
    print('SKIP: builds with a POSIX cc')
    raise SystemExit(0)
with tempfile.TemporaryDirectory(prefix='cpu-place-') as tmp:
    binary = Path(tmp) / 'test'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu17', '-O2', '-Wall', '-Wextra', '-Werror',
                    '-I' + str(root / 'include'),
                    str(root / 'runtime/platform/tests/test_cpu_place.c'),
                    str(root / 'runtime/platform/cpu_place.c'),
                    '-o', str(binary)], check=True)
    result = subprocess.run([str(binary)], timeout=60, capture_output=True, text=True)
    print(result.stdout.strip())
    if result.returncode:
        raise SystemExit('test_cpu_place failed')
