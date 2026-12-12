"""Native codegen tests. Build and execute on the supported x86-64 Linux host."""
import json
from pathlib import Path
import platform
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

NATIVE = Path(sys.argv.pop(1)).resolve()
LLVM = Path(sys.argv.pop(1)).resolve()
CC = shutil.which("cc")
TARGET = "x86_64-unknown-linux-gnu"

PROGRAM = """
@value = global i64 19, align 8
@addr = constant ptr @value, align 8
@numbers = constant [3 x i32] [i32 1, i32 2, i32 3]
declare i64 @ext(i64, i64, i64, i64, { ptr, i64 }, i64, i64)
declare { ptr, i64 } @echo({ ptr, i64 })
declare { i32, i1 } @llvm.sadd.with.overflow.i32(i32, i32)

define i64 @loop(i64 %n) {
entry:
  br label %start
start:
  %i = phi i64 [ 0, %entry ], [ %j, %body ]
  %a = phi i64 [ 3, %entry ], [ %b, %body ]
  %b = phi i64 [ 7, %entry ], [ %a, %body ]
  %sum = phi i64 [ 0, %entry ], [ %more, %body ]
  %ok = icmp ult i64 %i, %n
  br i1 %ok, label %body, label %exit
body:
  %more = add i64 %sum, %a
  %j = add i64 %i, 1
  br label %start
exit:
  ret i64 %sum
}

define i64 @signed_divide(i64 %n) {
entry:
  %q = sdiv i64 %n, 8
  ret i64 %q
}
define i64 @edge_phi(i64 %x) {
entry:
  %p = icmp sgt i64 %x, 6
  br i1 %p, label %left, label %right
left:
  %l = phi i64 [ %x, %entry ]
  %m = mul i64 %l, 8
  ret i64 %m
right:
  %r = phi i64 [ %x, %entry ]
  %s = add i64 %r, 1
  ret i64 %s
}
define i64 @cold_split(i64 %n) {
entry:
  %a = add i64 %n, 5
  %b = add i64 %n, 6
  %c = add i64 %n, 7
  %d = add i64 %n, 8
  %e = add i64 %n, 9
  %test = icmp ne i64 %n, 0
  %rare = add i64 %n, 77
  br i1 %test, label %hot, label %cold, !prof !0
hot:
  %ab = add i64 %a, %b
  %abc = add i64 %ab, %c
  %abcd = add i64 %abc, %d
  %all = add i64 %abcd, %e
  ret i64 %all
cold:
  ret i64 %rare
}

define i32 @float_compare(double %a, double %b, i32 %n) {
entry:
  %v = sitofp i32 %n to double
  %extra = fmul double %v, 2.0
  %x = fadd double %a, %extra
  %y = fcmp ugt double %x, %b
  %z = zext i1 %y to i32
  ret i32 %z
}
define i64 @"计算"(i64 %i) {
entry:
  %arr = getelementptr [3 x i32], ptr @numbers, i64 0, i64 %i
  %v = load i32, ptr %arr, align 4
  %ext = zext i32 %v to i64
  %p = load ptr, ptr @addr, align 8
  %first = insertvalue { ptr, i64 } poison, ptr %p, 0
  %pair = insertvalue { ptr, i64 } %first, i64 %ext, 1
  %r = call { ptr, i64 } @echo({ ptr, i64 } %pair)
  %t = call i64 @ext(i64 1, i64 2, i64 3, i64 4, { ptr, i64 } %r, i64 5, i64 6)
  ret i64 %t
}
define i32 @overflow(i32 %a, i32 %b) {
entry:
  %r = call { i32, i1 } @llvm.sadd.with.overflow.i32(i32 %a, i32 %b)
  %bad = extractvalue { i32, i1 } %r, 1
  %sum = extractvalue { i32, i1 } %r, 0
  %ans = select i1 %bad, i32 -72, i32 %sum
  ret i32 %ans
}
define i64 @extent(i64 %a, i64 %b, i64 %c, i64 %d, i64 %e, i64 %f, i64 %g, i64 %h) {
entry:
  %ab = mul i64 %a, 8
  %cd = add i64 %c, %d
  %ef = add i64 %e, %f
  %gh = add i64 %g, %h
  %efgh = add i64 %ef, %gh
  %bc = add i64 %b, %cd
  %middle = add i64 %efgh, %bc
  %out = add i64 %ab, %middle
  ret i64 %out
}
!0 = !{!"branch_weights", i32 1000, i32 1}
"""
HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <math.h>
#include <limits.h>
typedef struct { const uint64_t *address; uint64_t length; } Pair;
Pair echo(Pair x) { x.length *= 2; return x; }
uint64_t ext(uint64_t a,uint64_t b,uint64_t c,uint64_t d,Pair x,uint64_t e,uint64_t f) {
  return a+b+c+d+e+100*f+*x.address+x.length;
}
extern uint64_t loop(uint64_t n);
extern uint64_t compute(uint64_t n) __asm__("计算");
extern int float_compare(double, double, int);
extern int64_t signed_divide(int64_t);
extern uint64_t edge_phi(uint64_t);
extern uint64_t cold_split(uint64_t);
extern int overflow(int,int);
extern uint64_t extent(uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t,uint64_t);
int main(void) {
  for (uint64_t n=0;n<35;++n) {
    if(loop(n) != 10*(n/2)+3*(n%2)) return 2;
  }
  for (int64_t n=-100;n<=100;++n) if(signed_divide(n) != n/8) return 3;
  if(signed_divide(INT64_MIN) != INT64_MIN/8 || edge_phi(6)!=7 || edge_phi(7)!=56) return 4;
  if(cold_split(0)!=77 || cold_split(2)!=45) return 5;
  return !(compute(2)==640 && compute(0)==636 &&
           float_compare(1,5,2)==0 && float_compare(1,4,2)==1 &&
           float_compare(NAN,4,2)==1 && overflow(INT_MAX,1)==-72 &&
           overflow(10,2)==12 && extent(1,2,3,4,5,6,7,8)==43);
}
"""


def run(*args):
    return subprocess.run(args, text=True, capture_output=True, timeout=25)


def fingerprint(buf):
    h = 14695981039346656037
    for b in buf:
        h = ((h ^ b) * 1099511628211) & ((1 << 64) - 1)
    return f"{h:016x}"


class Native(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.src = self.root / "input.ll"
        self.out = self.root / "output.o"

    def good(self, *cmd):
        res = run(*cmd)
        self.assertEqual(res.returncode, 0, f"{cmd}:\n{res.stdout}\n{res.stderr}")
        return res

    def test_native_elf_is_relocatable_and_deterministic(self):
        self.src.write_text(PROGRAM, encoding="utf-8")
        self.good(NATIVE, "-i", self.src, "-o", self.out, "--opt", "2")
        first = self.out.read_bytes()
        self.assertEqual(first[:7], b"\x7fELF\x02\x01\x01")
        self.assertEqual(struct.unpack_from("<HH", first, 16), (1, 62))
        self.assertIn("计算".encode(), first)
        self.assertIn(b".rela.text\x00", first)
        self.good(NATIVE, "--engine", "native", "-i", self.src, "-o", self.out, "--opt", "2")
        self.assertEqual(first, self.out.read_bytes())

    def test_pressure_spill_is_deferred_to_cold_successor(self):
        self.src.write_text(PROGRAM, encoding="utf-8")
        assembly = self.root / "output.s"
        self.good(NATIVE, "-i", self.src, "-o", assembly, "--opt", "2", "--emit", "asm")
        f = assembly.read_text(encoding="utf-8").split('"cold_split":\n', 1)[1]
        f = f.split('.size "cold_split"', 1)[0]
        self.assertRegex(f, r"movq %r10, -[0-9]+\(%rbp\)")

    def test_manifest_validation_is_shared_and_atomic(self):
        self.src.write_text("define i32 @main(){ ret i32 0 }\n", encoding="utf-8")
        sidecar = self.src.with_suffix(".manifest.json")
        manifest = dict(schema=1, llvm_ir_version=18, runtime_abi="nova-runtime-v1",
                        target=TARGET, data_layout="",
                        ir_fingerprint_fnv1a64=fingerprint(self.src.read_bytes()))
        for backend in (NATIVE, LLVM):
            sidecar.write_text(json.dumps(manifest), encoding="utf-8")
            self.good(backend, "-i", self.src, "-o", self.out)
            before = self.out.read_bytes()
            for field, bad in [
                ("ir_fingerprint_fnv1a64", "0000000000000001"),
                ("runtime_abi", "another"),
                ("target", "aarch64-unknown-linux-gnu"),
                ("data_layout", "e-m:e-i64:64"),
            ]:
                sidecar.write_text(json.dumps(dict(manifest, **{field: bad})), encoding="utf-8")
                self.assertNotEqual(run(backend, "-i", self.src, "-o", self.out).returncode, 0)
                self.assertEqual(self.out.read_bytes(), before)

    def test_reject_unsupported_code_without_output(self):
        self.src.write_text("define i32 @atomic(ptr %p) { %x = load atomic i32, ptr %p seq_cst, align 4 ret i32 %x }")
        bad = run(NATIVE, "-i", self.src, "-o", self.out)
        self.assertNotEqual(bad.returncode, 0)
        self.assertIn("atomic/volatile load unsupported", bad.stderr)
        self.assertFalse(self.out.exists())

    @unittest.skipUnless(platform.system() == "Linux" and platform.machine() == "x86_64" and CC,
                         "execution needs an x86-64 Linux C toolchain")
    def test_executable_and_assembly_match_llvm(self):
        self.src.write_text(PROGRAM, encoding="utf-8")
        harness = self.root / "check.c"
        exe = self.root / "check"
        harness.write_text(HARNESS, encoding="utf-8")
        for backend, level, form in [(LLVM, "0", "obj"), (NATIVE, "0", "obj"),
                                      (NATIVE, "2", "obj"), (NATIVE, "2", "asm")]:
            with self.subTest(backend=backend.name,level=level,form=form):
                artifact = self.root / ("test.o" if form=="obj" else "test.s")
                self.good(backend, "-i", self.src, "-o", artifact, "--opt", level, "--emit", form)
                self.good(CC, "-no-pie", harness, artifact, "-o", exe)
                self.good(exe)


if __name__ == "__main__":
    unittest.main()
