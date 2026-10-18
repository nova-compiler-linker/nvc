#!/usr/bin/env python3
"""Compare Nova backend codegen to llc-18 for pinned x86-64 LLVM IR cases.

This checks object format and exported defined symbols, not byte equality or
upstream lit/FileCheck assertions.
"""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

BACKEND = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else None
sys.argv = [sys.argv[0]]
CORPUS = Path(__file__).resolve().parent / "upstream" / "llvm18"
OTHER_TARGETS = {"2008-12-01-loop-iv-used-outside-loop.ll",
                 "2009-02-04-sext-i64-gep.ll"}

def run(command):
    result = subprocess.run(command, capture_output=True, text=True, timeout=90)
    if result.returncode:
        raise AssertionError(f"command: {command}\nexit={result.returncode}\n{result.stderr}")
    return result.stdout

class DifferentialTests(unittest.TestCase):
    def test_llc_18_compatible_object_output(self):
        llc = shutil.which("llc-18")
        nm = shutil.which("llvm-nm-18")
        obj = shutil.which("llvm-readobj-18")
        if not all((llc, nm, obj)):
            self.skipTest("llc-18, llvm-nm-18 and llvm-readobj-18 required")
        cases = sorted(f for f in CORPUS.glob("*.ll")
                       if f.name not in OTHER_TARGETS)
        self.assertEqual(len(cases), 10, "pinned LLVM 18 corpus changed")
        with tempfile.TemporaryDirectory(prefix="nova-llc-diff-") as root:
            folder = Path(root)
            for fixture in cases:
                for opt in (0, 2):
                    with self.subTest(fixture=fixture.name, opt=opt):
                        ours = folder / "ours.o"
                        expected = folder / "reference.o"
                        run([str(BACKEND), "-i", str(fixture),
                             "-o", str(ours), "--opt", str(opt)])
                        run([llc, "-mtriple=x86_64-unknown-linux-gnu",
                             "-mcpu=generic", "-relocation-model=static",
                             "-code-model=small", f"-O{opt}", "-filetype=obj",
                             str(fixture), "-o", str(expected)])
                        def symbols(file):
                            return sorted(run([nm, "--defined-only", "--extern-only",
                                               "--format=just-symbols", str(file)]).splitlines())
                        self.assertEqual(symbols(ours), symbols(expected))
                        for file in (ours, expected):
                            info = run([obj, "--file-headers", str(file)])
                            self.assertIn("Format: elf64-x86-64", info)
                            self.assertIn("Type: Relocatable", info)
                            self.assertIn("Machine: EM_X86_64", info)

if __name__ == "__main__":
    if BACKEND is None:
        raise SystemExit("usage: test_llc_differential.py /path/to/backend")
    unittest.main(verbosity=2)
