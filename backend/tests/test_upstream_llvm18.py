#!/usr/bin/env python3
"""Pinned upstream LLVM 18 X86 .ll corpus: backend object and asm output tests.

The upstream FileCheck expectations are NOT executed by this test.
See upstream/README.md for provenance, licenses, and scope.
"""
from hashlib import sha256
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

BACKEND = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else None
sys.argv = [sys.argv[0]]
ROOT = Path(__file__).resolve().parent / "upstream" / "llvm18"
DIGESTS = {
    "2004-03-30-Select-Max.ll": "129203ca2c62085c19e98a0cbd08466f872eb64437ab170a47e2e6d06f59fc9a",
    "2006-10-19-SwitchUnnecessaryBranching.ll": "c34726576394574afe9cc813360ab9edbf6c9186822616efd2921dd67bc2f38e",
    "2007-03-15-GEP-Idx-Sink.ll": "8b84a916ba7a0331952773c526312eca21c93847a6f3db27524d264391a1f3cf",
    "2008-12-01-loop-iv-used-outside-loop.ll": "e04653df0965aeafaf894ebcf0162e95a99d5836c979c128a739855b04aa7a77",
    "2009-02-04-sext-i64-gep.ll": "e1809ce913cf82e2f50037ba41318fee90ec108b81063c8ef590aec4069b0791",
    "2020_12_02_decrementing_loop.ll": "ea3b0ba93bbd5d5265db81e949b6046dba50202c849ba77ce5a32d0bd22984f2",
    "SwitchLowering.ll": "fb45498298b543ed4902a44e45518fa20c94818ed97b076ff900c545599a45f0",
    "add-i64.ll": "0526b6d8afad659c04944ecc1b9abf1086d3a3c4997956ba58231e8799bac0ce",
    "add-sub-nsw-nuw.ll": "37fbb691f582db961e5cf9569231e9c5141046168825fa9b9799c095433577a7",
    "and-with-overflow.ll": "5b88b19db0a410133660cc248dd259248c6aee66316bc41985c2008d288d9d86",
    "atomic-add.ll": "46ca9cb540df4787db482f66178d4a6ad1a96fc033a2622f6db96130d2d4a71f",
    "atomic-load-store.ll": "9743bae5272fbf8b7c3361952cf4e2ecf61ddbebb139e9cff90418291d21b558",
}
WRONG_TARGET = {
    "2008-12-01-loop-iv-used-outside-loop.ll": "i386-apple-darwin9.5",
    "2009-02-04-sext-i64-gep.ll": "i386-pc-linux-gnu",
}

class OfficialIR(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="nova-official-ir-")
        self.addCleanup(self.tmp.cleanup)
        self.output = Path(self.tmp.name)

    def invoke(self, source, path, *args):
        return subprocess.run(
            [str(BACKEND), "-i", str(source), "-o", str(path), *args],
            capture_output=True, text=True, timeout=90)

    def test_corpus(self):
        for name, expected_sha in DIGESTS.items():
            with self.subTest(source=name):
                source = ROOT / name
                self.assertTrue(source.is_file(), f"missing pinned LLVM fixture {source}")
                self.assertEqual(sha256(source.read_bytes()).hexdigest(), expected_sha)
                obj = self.output / (name + ".o")
                if name in WRONG_TARGET:
                    result = self.invoke(source, obj)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn("differs from selected target", result.stderr)
                    self.assertFalse(obj.exists())
                    continue
                for level in (0, 1, 2, 3):
                    with self.subTest(source=name, opt=level):
                        target = self.output / (name + f".O{level}.o")
                        result = self.invoke(source, target, "--opt", str(level))
                        self.assertEqual(result.returncode, 0, result.stderr)
                        data = target.read_bytes()
                        self.assertGreaterEqual(len(data), 20)
                        self.assertEqual(data[:6], b"\x7fELF\x02\x01")
                        self.assertEqual(struct.unpack_from("<HH", data, 16),
                                         (1, 62), "ELF ET_REL, EM_X86_64")
                assembly = self.output / (name + ".s")
                result = self.invoke(source, assembly, "--emit", "asm")
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertGreater(assembly.stat().st_size, 0)

if __name__ == "__main__":
    if BACKEND is None:
        raise SystemExit("usage: test_upstream_llvm18.py /path/to/nova-llvm-backend")
    unittest.main(verbosity=2)
