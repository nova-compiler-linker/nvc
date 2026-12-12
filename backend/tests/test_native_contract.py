"""Executable interoperability and fail-closed CLI tests for the static profile.

Run: python3 test_native_contract.py NATIVE_BACKEND LLVM_BACKEND -v
CC selects the C compiler/assembler driver (default: cc). This is a backend
test, not a replacement for the real NVC, Runtime, NVLD and NVP suites.
"""

import os
import re
from pathlib import Path
import tempfile
import unittest

from native_test_support import compile_ir, linux_tools, run


FIXTURES = Path(__file__).resolve().with_name("native_contract")


class Contract(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="nova contract ")
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)

    def test_bidirectional_abi(self):
        registers = self.root / "abi_probe.o"
        run(*CC, "-c", FIXTURES / "abi_probe.S", "-o", registers)
        self.interop("", registers)

    def test_byval_copy_and_alignment(self):
        self.interop("byval_")

    def interop(self, prefix, *extra):
        oracle = self.root / "oracle.o"
        run(*CC, "-O2", "-std=c11", "-c", FIXTURES / (prefix + "oracle.c"), "-o", oracle)
        for level in range(4):
            parts = {}
            for backend in (NATIVE, LLVM):
                for side in ("sender", "receiver"):
                    name = "native" if backend == NATIVE else "llvm"
                    obj = self.root / f"{name}_{side}.o"
                    compile_ir(backend, FIXTURES / (prefix + side + ".ll"), obj, level)
                    parts[name, side] = obj

            # The all-LLVM case checks the handwritten IR, C and assembly
            # oracle. In particular, it is *not* an oracle for expected values.
            for caller, callee in (("llvm", "llvm"), ("native", "llvm"),
                                   ("llvm", "native"), ("native", "native")):
                with self.subTest(level=level, caller=caller, callee=callee):
                    executable = self.root / "check"
                    run(*CC, "-no-pie", oracle, *extra, parts[caller, "sender"],
                        parts[callee, "receiver"], "-o", executable)
                    run(executable)
                    print(f"{prefix}oracle O{level}: {caller} -> {callee}: ABI oracle passed")

    def test_unsupported_inputs_preserve_published_object(self):
        # Legal LLVM inputs outside the native profile. Starting from an
        # existing valid object distinguishes rejection from failed publishing.
        src, obj = self.root / "file.ll", self.root / "file.o"
        good = "define i32 @main() { ret i32 42 }\n"
        src.write_text(good)
        compile_ir(NATIVE, src, obj, 2)
        original = obj.read_bytes()
        for case, ir, options in [
            ("layout", 'target datalayout = "e-i64:32"\n' + good, ()),
            ("other-target", 'target triple = "aarch64-unknown-linux-gnu"\n' + good, ()),
            ("pic", good, ("--reloc-model", "pic")),
            ("cpu", good, ("--cpu", "skylake")),
            ("tls", "@local = thread_local global i64 0\n" + good, ()),
            ("vararg", good + "define void @more(i32 %x, ...) { ret void }", ()),
            ("vector", good + "define <4 x i32> @v(<4 x i32> %x) { ret <4 x i32> %x }", ()),
            ("byval-size", good + "define void @huge(ptr byval([65537 x i8]) %p)"
             " { ret void }", ()),
            ("byval-alignment", good + "define void @overaligned(ptr byval(i64) align 32 %p)"
             " { ret void }", ()),
            ("byval-call", good + "declare void @callee(ptr byval(i64) align 8)\n"
             "define void @sender(ptr %p) { call void @callee(ptr %p) ret void }", ()),
            ("atomic", good + "define i32 @a(ptr %p) {\n"
             "  %x = load atomic i32, ptr %p monotonic, align 4\n  ret i32 %x\n}", ()),
            ("dynamic-alloca", good + "define void @dyn(i32 %n) {\n"
             "  %p = alloca i8, i32 %n\n  store i8 1, ptr %p\n  ret void\n}", ()),
        ]:
            with self.subTest(case=case):
                src.write_text(ir)
                run(NATIVE, "-i", src, "-o", obj, *options, reject=True)
                self.assertEqual(obj.read_bytes(), original)
                self.assertEqual(list(self.root.glob("file.o.tmp-*")), [])

    def test_deferred_spill_is_confined_to_cold_successor(self):
        # The exact physical scratch register and frame offset may vary.
        # Check placement, not merely the presence of a spill somewhere.
        output = self.root / "control.s"
        result = run(NATIVE, "-i", FIXTURES / "control.ll", "-o", output,
                     "--emit", "asm", "--native-trace", "--opt", 2)
        self.assertIn("native cold spill cold_edge block=2 ", result.stderr)
        function = output.read_text().split('"cold_edge":', 1)[1].split('.size', 1)[0]
        common, cold = re.split(r"\.L__nova_native_\d+_b2:\s*", function, maxsplit=1)
        write = re.match(r"movq\s+%\w+, (-\d+\(%rbp\))", cold)
        self.assertIsNotNone(write, cold)
        slot = write.group(1)
        self.assertNotIn(slot, common)
        self.assertIn("movq " + slot + ",", cold)

    def test_manifest_discovery_does_not_overwrite_inputs(self):
        src = self.root / "message.ll"
        src.write_text("define i32 @main() { ret i32 42 }\n")
        first = self.root / "message.ll.json"
        second = self.root / "message.manifest.json"
        first.write_bytes(b"{")
        second.write_bytes(b"[]")
        output = self.root / "result.o"
        for backend in (NATIVE, LLVM):
            with self.subTest(backend=backend.name):
                ambiguous = run(backend, "-i", src, "-o", output, reject=True)
                self.assertIn("ambiguous", ambiguous.stderr.lower())
                self.assertFalse(output.exists())
                run(backend, "-i", src, "-o", output, "--manifest", first, reject=True)
                self.assertFalse(output.exists())
                for alias in ("hard", "soft"):
                    name = self.root / (alias + backend.name)
                    if alias == "hard":
                        os.link(first, name)
                    else:
                        name.symlink_to(first)
                    result = run(backend, "-i", src, "-o", name, "--manifest", first,
                                 reject=True)
                    self.assertIn("overwrite", result.stderr.lower())
                    self.assertTrue(name.samefile(first))
                self.assertEqual(first.read_bytes(), b"{")
                self.assertEqual(second.read_bytes(), b"[]")


if __name__ == "__main__":
    NATIVE, LLVM, CC = linux_tools()
    unittest.main()
