"""Check native CLI output with an independent ELF reader and executable oracle.

Run: python3 test_native_elf.py NATIVE_BACKEND CXX
"""
from pathlib import Path
import platform
import struct
import sys
import tempfile
from typing import NamedTuple
import unittest

from native_test_support import compile_ir, run

FIXTURES = Path(__file__).resolve().parent / "native_elf"
NATIVE = Path(sys.argv.pop(1)).resolve()
CXX = sys.argv.pop(1)


class Section(NamedTuple):
    name: int
    kind: int
    flags: int
    addr: int
    offset: int
    size: int
    link: int
    info: int
    align: int
    stride: int


def cstring(data, offset):
    return data[offset:data.index(b"\0", offset)].decode("utf-8")


class NativeELF(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)

    def sections(self, data):
        self.assertEqual(data[:7], b"\x7fELF\x02\x01\x01")
        self.assertEqual(struct.unpack_from("<HHI", data, 16), (1, 62, 1))
        base, = struct.unpack_from("<Q", data, 40)
        stride, count, names = struct.unpack_from("<HHH", data, 58)
        self.assertEqual(stride, 64)
        self.assertEqual(base % 8, 0)
        self.assertLessEqual(base + stride * count, len(data))
        rows = [Section(*struct.unpack_from("<IIQQQQIIQQ", data, base + stride * i))
                for i in range(count)]
        self.assertFalse(any(rows[0]))
        sections = {}
        for idx, row in enumerate(rows[1:], 1):
            self.assertGreater(row.align, 0)
            self.assertEqual(row.align & (row.align - 1), 0)
            self.assertEqual(row.offset % row.align, 0)
            if row.kind != 8:   # NOBITS has no bytes on disk
                self.assertLessEqual(row.offset + row.size, base)
            name = cstring(data, rows[names].offset + row.name)
            self.assertNotIn(name, sections)
            sections[name] = (idx, row)
        return sections

    def check_storage(self, data):
        self.assertLess(len(data), 16384, "BSS reservation materialized in the object")
        sections = self.sections(data)
        bss_idx, bss = sections[".bss"]
        self.assertEqual((bss.kind, bss.align, bss.flags), (8, 4096, 3))
        self.assertEqual(bss.size, 4096 + 33554432 + 8)
        self.assertEqual(sections[".text"][1].flags, 6)
        self.assertEqual(sections[".text"][1].align, 64)
        self.assertEqual(sections[".data"][1].flags, 3)
        self.assertEqual(sections[".rodata"][1].flags, 2)
        self.assertEqual(sections[".note.GNU-stack"][1].flags, 0)

        sym_idx, table = sections[".symtab"]
        string_idx, strings = sections[".strtab"]
        self.assertEqual((table.kind, table.link, table.stride), (2, string_idx, 24))
        names, symbols = [], {}
        for i in range(table.size // table.stride):
            label, info, vis, ndx, offset, size = struct.unpack_from(
                "<IBBHQQ", data, table.offset + i * table.stride)
            name = cstring(data, strings.offset + label)
            self.assertNotIn(name, symbols)
            self.assertEqual(info >> 4, int(i >= table.info))
            self.assertEqual(vis, 0)
            names.append(name)
            symbols[name] = (ndx, offset, size)
        self.assertEqual(symbols["head"], (bss_idx, 0, 1))
        self.assertEqual(symbols["arena"], (bss_idx, 4096, 33554432))
        self.assertEqual(symbols["slot"], (bss_idx, 4096 + 33554432, 8))
        self.assertEqual(symbols["minus"][0], sections[".data"][0])
        self.assertEqual(symbols["rozero"][0], sections[".rodata"][0])
        self.assertEqual(symbols["inspect"], (0, 0, 0))
        self.assertEqual(symbols["external_value"], (0, 0, 0))
        self.assertEqual(symbols["read_global"][1] % 64, 0)

        relocations = []
        for dest in (".text", ".data", ".rodata"):
            target_idx, target = sections[dest]
            _, rela = sections[".rela" + dest]
            self.assertEqual((rela.kind, rela.link, rela.info, rela.stride),
                             (4, sym_idx, target_idx, 24))
            end = 0
            for i in range(rela.offset, rela.offset + rela.size, rela.stride):
                offset, info, addend = struct.unpack_from("<QQq", data, i)
                kind, symbol = info & 0xFFFFFFFF, names[info >> 32]
                width = 8 if kind == 1 else 4
                self.assertGreaterEqual(offset, end)
                end = offset + width
                self.assertLessEqual(end, target.size)
                self.assertEqual(data[target.offset + offset:target.offset + end], bytes(width))
                relocations.append((dest, kind, symbol, addend))
        self.assertIn((".text", 2, "arena", -4), relocations)
        self.assertIn((".text", 4, "inspect", -4), relocations)
        self.assertIn((".rodata", 1, "arena", 32), relocations)
        self.assertIn((".rodata", 1, "external_value", 0), relocations)
        self.assertIn((".data", 1, "arena", -1), relocations)

    def test_object_and_assembly(self):
        harness, exe = self.root / "harness.o", self.root / "exe"
        run(CXX, "-std=c++17", "-c", FIXTURES / "storage.cpp", "-o", harness)
        for level in range(4):
            with self.subTest(level=level):
                for suffix in [".o", ".s"]:
                    target = self.root / ("program" + suffix)
                    compile_ir(NATIVE, FIXTURES / "storage.ll", target, level)
                    original = target.read_bytes()
                    compile_ir(NATIVE, FIXTURES / "storage.ll", target, level)
                    self.assertEqual(target.read_bytes(), original)
                    if suffix == ".o":
                        self.check_storage(original)
                    else:
                        self.assertIn(b".zero 33554432", original)
                    run(CXX, "-no-pie", harness, target, "-o", exe)
                    run(exe)

    def test_no_relocations(self):
        source, target = self.root / "empty.ll", self.root / "empty.o"
        source.write_text("define i32 @f() { ret i32 1 }\n")
        compile_ir(NATIVE, source, target, 2)
        sections = self.sections(target.read_bytes())
        self.assertFalse(any(s.kind == 4 for _, s in sections.values()))

    def test_reject_unsupported_layout_before_publication(self):
        source, target = self.root / "large.ll", self.root / "large.o"
        target.write_bytes(b"old")
        for declaration in ("@x = global [2147483648 x i8] zeroinitializer",
                            "@x = global i64 0, align 8192",
                            "@x = constant [67108865 x i8] zeroinitializer"):
            with self.subTest(declaration=declaration):
                source.write_text(declaration + "\n")
                bad = run(NATIVE, "-i", source, "-o", target, reject=True)
                self.assertIn("global section exceeds supported limits", bad.stderr)
                self.assertEqual(target.read_bytes(), b"old")

    def test_internal_layout_and_encoding_invariants(self):
        exe = self.root / "layout"
        run(CXX, "-std=c++17", "-I", FIXTURES.parents[1] / "src" / "native",
            FIXTURES / "layout.cpp", "-o", exe, timeout=60)
        run(exe)


if __name__ == "__main__":
    if platform.system() != "Linux" or platform.machine() != "x86_64":
        raise SystemExit(77)
    unittest.main(verbosity=2)
