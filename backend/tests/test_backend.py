#!/usr/bin/env python3
"""Black-box integration tests for the Nova LLVM backend; no Nova front-end needed."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

BACKEND = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else None
sys.argv = [sys.argv[0]]

def tool(name):
    return shutil.which(name)

class BackendTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="nova-backend-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def path(self, name):
        return self.root / name

    def ir(self, name, content):
        path = self.path(name)
        path.write_text(content, encoding="utf-8")
        return path

    def run_backend(self, src, out, *args, success=True):
        result = subprocess.run([str(BACKEND), "-i", str(src), "-o", str(out), *args],
                                capture_output=True, text=True)
        if success:
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertTrue(out.exists(), "missing generated output")
        else:
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(out.exists(), "invalid input must not produce output")
        return result

    def link_run(self, objects, status, no_pie=True):
        cc = tool("clang-18") or tool("clang")
        if not cc:
            self.skipTest("clang is required for the temporary LLD integration test")
        exe = self.path("program")
        cmd = [cc, "-fuse-ld=lld"]
        if no_pie:
            cmd.append("-no-pie")
        cmd += [*[str(x) for x in objects], "-o", str(exe)]
        proc = subprocess.run(cmd, capture_output=True, text=True)
        self.assertEqual(proc.returncode, 0, proc.stderr)
        proc = subprocess.run([str(exe)], capture_output=True, text=True)
        self.assertEqual(proc.returncode, status, proc.stderr)

    def test_single_module_object_and_link(self):
        src = self.ir("main.ll", """
define i32 @main() {
entry:
  ret i32 42
}
""")
        obj = self.path("main.o")
        self.run_backend(src, obj)
        self.assertEqual(obj.read_bytes()[:4], b"\x7fELF")
        self.link_run([obj], 42)

    def test_pic_relocation_links_with_default_pie(self):
        src = self.ir("pic.ll", """
target triple = "x86_64-unknown-linux-gnu"
@message = private unnamed_addr constant [6 x i8] c"hello\00"
define i32 @main() {
entry:
  ret i32 42
}
""")
        obj = self.path("pic.o")
        self.run_backend(src, obj, "--reloc-model", "pic")
        self.assertEqual(obj.read_bytes()[:4], b"\x7fELF")
        # No -no-pie: the PIC object must be usable by the host's default PIE link.
        self.link_run([obj], 42, no_pie=False)

    def test_invalid_reloc_model_is_rejected(self):
        src = self.ir("valid.ll", "define i32 @main() { ret i32 42 }\n")
        result = self.run_backend(src, self.path("bad.o"), "--reloc-model", "bogus", success=False)
        self.assertIn("--reloc-model", result.stderr)

    def test_cross_module_symbol_resolution(self):
        math = self.ir("math.ll", """
define i32 @nova_add(i32 %a, i32 %b) {
entry:
  %sum = add i32 %a, %b
  ret i32 %sum
}
""")
        main = self.ir("main.ll", """
declare i32 @nova_add(i32, i32)
define i32 @main() {
entry:
  %answer = call i32 @nova_add(i32 19, i32 23)
  ret i32 %answer
}
""")
        a, b = self.path("math.o"), self.path("main.o")
        self.run_backend(math, a)
        self.run_backend(main, b, "--opt", "2")
        self.link_run([b, a], 42)

    def test_global_pointer_table_and_indirect_call(self):
        # Models the relocation patterns used by Nova vtables.
        defs = self.ir("table.ll", """
@nova_vtable = global [1 x ptr] [ptr @nova_method], align 8
define i32 @nova_method(ptr %self) {
entry:
  ret i32 42
}
""")
        use = self.ir("vcall.ll", """
@nova_vtable = external global [1 x ptr]
define i32 @main() {
entry:
  %slot = getelementptr inbounds [1 x ptr], ptr @nova_vtable, i64 0, i64 0
  %fn = load ptr, ptr %slot, align 8
  %result = call i32 %fn(ptr null)
  ret i32 %result
}
""")
        a, b = self.path("table.o"), self.path("vcall.o")
        self.run_backend(defs, a)
        self.run_backend(use, b)
        self.link_run([b, a], 42)

    def test_link_native_runtime_symbol(self):
        # The Nova backend uses external declarations, not a private linker ABI.
        src = self.ir("uses_runtime.ll", """
declare i32 @nova_runtime_identity(i32)
define i32 @main() {
entry:
  %x = call i32 @nova_runtime_identity(i32 42)
  ret i32 %x
}
""")
        obj = self.path("uses_runtime.o")
        self.run_backend(src, obj)
        cc = tool("clang-18") or tool("clang")
        if not cc:
            self.skipTest("clang required for runtime stub")
        runtime_src = self.path("runtime.c")
        runtime_src.write_text("int nova_runtime_identity(int x) { return x; }\n",
                               encoding="utf-8")
        rt_obj = self.path("runtime.o")
        result = subprocess.run([cc, "-c", str(runtime_src), "-o", str(rt_obj)],
                                capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.link_run([obj, rt_obj], 42)

    def test_assembly(self):
        src = self.ir("input.ll", "define i32 @answer() { ret i32 42 }\n")
        dest = self.path("output.s")
        self.run_backend(src, dest, "--emit", "asm")
        self.assertIn("answer:", dest.read_text(encoding="utf-8"))

    def test_invalid_ir_is_rejected(self):
        src = self.ir("bad.ll", "this is not llvm ir\n")
        result = self.run_backend(src, self.path("bad.o"), success=False)
        self.assertIn("error:", result.stderr.lower())

    def test_invalid_function_return_is_rejected(self):
        src = self.ir("invalid.ll", """
define i32 @main() {
entry:
  ret void
}
""")
        result = self.run_backend(src, self.path("invalid.o"), success=False)
        self.assertIn("error:", result.stderr.lower())

    def test_mismatched_triple_is_rejected(self):
        src = self.ir("bad_target.ll", '''
target triple = "aarch64-unknown-linux-gnu"
define i32 @main() { ret i32 0 }
''')
        result = self.run_backend(src, self.path("bad_target.o"), success=False)
        self.assertIn("triple", result.stderr)

    def test_unsupported_target_is_rejected(self):
        src = self.ir("main.ll", "define i32 @main() { ret i32 0 }\n")
        result = self.run_backend(src, self.path("bad.o"),
                                  "--target", "aarch64-unknown-linux-gnu", success=False)
        self.assertIn("only x86-64", result.stderr)

    def test_datalayout_mismatch_is_rejected(self):
        src = self.ir("bad_layout.ll", '''
target datalayout = "e-p:32:32"
target triple = "x86_64-unknown-linux-gnu"
define i32 @main() { ret i32 0 }
''')
        result = self.run_backend(src, self.path("bad_layout.o"), success=False)
        self.assertIn("DataLayout", result.stderr)

    def test_bad_input_preserves_existing_output(self):
        bad = self.ir("bad.ll", "this is not llvm ir\n")
        dest = self.path("existing.o")
        dest.write_bytes(b"previous-correct-object")
        result = subprocess.run([str(BACKEND), "-i", str(bad), "-o", str(dest)],
                                capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(dest.read_bytes(), b"previous-correct-object")
        self.assertFalse(list(self.root.glob("existing.o.tmp-*")))

    def test_layout_mismatch_preserves_existing_output(self):
        bad = self.ir("mismatched.ll", '''
target datalayout = "e-p:32:32"
define i32 @main() { ret i32 0 }
''')
        dest = self.path("existing.o")
        dest.write_bytes(b"previous-correct-object")
        result = subprocess.run([str(BACKEND), "-i", str(bad), "-o", str(dest)],
                                capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("DataLayout", result.stderr)
        self.assertEqual(dest.read_bytes(), b"previous-correct-object")
        self.assertFalse(list(self.root.glob("existing.o.tmp-*")))

    def test_existing_output_replaced_on_success(self):
        src = self.ir("good.ll", "define i32 @main() { ret i32 42 }\n")
        dest = self.path("existing.o")
        dest.write_bytes(b"old-data")
        self.run_backend(src, dest)
        self.assertEqual(dest.read_bytes()[:4], b"\x7fELF")
        self.assertFalse(list(self.root.glob("existing.o.tmp-*")))

    def test_input_output_hardlink_alias_rejected(self):
        src = self.ir("valid.ll", "define i32 @main() { ret i32 42 }\n")
        alias = self.path("alias.o")
        os.link(src, alias)
        original = src.read_bytes()
        result = subprocess.run([str(BACKEND), "-i", str(src), "-o", str(alias)],
                                capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("same file", result.stderr)
        self.assertEqual(src.read_bytes(), original)

    def test_input_output_symlink_alias_rejected(self):
        src = self.ir("valid.ll", "define i32 @main() { ret i32 42 }\n")
        alias = self.path("alias.o")
        alias.symlink_to(src)
        result = subprocess.run([str(BACKEND), "-i", str(src), "-o", str(alias)],
                                capture_output=True, text=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("same file", result.stderr)
        self.assertTrue(alias.is_symlink())

    def test_missing_output_directory_rejected(self):
        src = self.ir("valid.ll", "define i32 @main() { ret i32 42 }\n")
        obj = self.path("nonexistent-dir") / "main.o"
        result = self.run_backend(src, obj, success=False)
        self.assertIn("temporary file", result.stderr)

    def test_invalid_opt_does_not_create_output(self):
        src = self.ir("valid.ll", "define i32 @main() { ret i32 42 }\n")
        output = self.path("bad.o")
        result = self.run_backend(src, output, "--opt", "9", success=False)
        self.assertIn("--opt must", result.stderr)

    def test_bitcode_input(self):
        assembler = tool("llvm-as-18")
        if not assembler:
            self.skipTest("llvm-as-18 not installed")
        source = self.ir("code.ll", "define i32 @main() { ret i32 17 }\n")
        bitcode = self.path("code.bc")
        subprocess.run([assembler, str(source), "-o", str(bitcode)], check=True)
        obj = self.path("code.o")
        self.run_backend(bitcode, obj)
        self.link_run([obj], 17)

if __name__ == "__main__":
    if BACKEND is None:
        raise SystemExit("usage: test_backend.py /path/to/nova-llvm-backend")
    unittest.main(verbosity=2)
