#!/usr/bin/env python3
"""Proof that the public C++ API works without invoking the backend CLI."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

EXAMPLE = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else None
sys.argv = [sys.argv[0]]

class InProcess(unittest.TestCase):
    def test_module_to_executable(self):
        clang = shutil.which("clang-18")
        if clang is None:
            self.skipTest("clang-18 required for executable link test")
        with tempfile.TemporaryDirectory(prefix="nova-inprocess-") as folder:
            root = Path(folder)
            obj, exe = root / "example.o", root / "example"
            for cmd in ([str(EXAMPLE), str(obj)],
                        [clang, "-fuse-ld=lld", "-no-pie", str(obj), "-o", str(exe)]):
                p = subprocess.run(cmd, capture_output=True, text=True)
                self.assertEqual(p.returncode, 0, p.stderr)
            p = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(p.returncode, 42, p.stderr)

if __name__ == "__main__":
    if EXAMPLE is None:
        raise SystemExit("usage: test_inprocess.py /path/to/inprocess-example")
    unittest.main(verbosity=2)
