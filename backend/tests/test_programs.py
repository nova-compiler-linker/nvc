#!/usr/bin/env python3
"""Executable behavioral tests through Clang 18 IR -> Nova backend -> LLD.

Clang generates independently varied LLVM 18 IR; the Nova backend is used for
every object. These tests verify machine-code behavior, not Nova language lowering.
"""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

BACKEND = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else None
sys.argv = [sys.argv[0]]

# Each self-checking C program must exit 0 on success.
CASES = {
    "branch_phi": """
int pick(int test, int a, int b) { return test ? a : b; }
int main(void) { return pick(1, 42, 0) != 42 || pick(0, 0, 42) != 42; }
""",
    "loop_sum": """
int sum(int n) { int x = 0; for (int i=1; i<=n; ++i) x += i; return x; }
int main(void) { return sum(100) != 5050; }
""",
    "recursive_calls": """
int fib(int n) { return n < 2 ? n : fib(n-1) + fib(n-2); }
int main(void) { return fib(10) != 55; }
""",
    "floating_point": """
double calculate(double a) { return a * a + 0.5; }
int main(void) { return calculate(3.0) != 9.5; }
""",
    "stack_memory_array": """
int sum(int *p) { return p[0] + p[1] + p[2] + p[3]; }
int main(void) { int a[4] = {2, 4, 8, 16}; return sum(a) != 30; }
""",
    "struct_gep": """
struct Record { char tag; double value; long count; };
long inspect(struct Record *r) { return r->count + (long)r->value + r->tag; }
int main(void) { struct Record r = {1, 2.5, 39}; return inspect(&r) != 42; }
""",
    "switch_lowering": """
int translate(int n) {
  switch(n) { case 0: return 10; case 4: return 40; case 9: return 90;
              default: return 7; }
}
int main(void) { return translate(4)!=40 || translate(9)!=90 || translate(3)!=7; }
""",
    "global_data_and_string": """
volatile int global = 40;
const char message[] = "Nova";
int main(void) { return global+2!=42 || message[0]!='N' || message[3]!='a'; }
""",
    "indirect_function_pointer": """
int inc(int n) { return n + 1; }
int dec(int n) { return n - 1; }
int call(int (*f)(int), int arg) { return f(arg); }
int main(void) { return call(inc,41)!=42 || call(dec,43)!=42; }
""",
    "signed_overflow_detection": """
#include <limits.h>
int main(void) {
  int r = 0;
  int flag = __builtin_add_overflow(INT_MAX,1,&r);
  return !flag;
}
""",
    "memcpy_intrinsic": """
struct Payload { long a; int b; char c[12]; };
int main(void) {
  struct Payload a = { 40, 2, "hello" }, b = {0};
  __builtin_memcpy(&b, &a, sizeof(b));
  return b.a + b.b != 42 || b.c[0] != 'h';
}
""",
    "integer_64bit_division": """
long f(long x) { return (x * 1000003L) / 1000003L; }
int main(void) { return f(1000003L) != 1000003L; }
""",
    "sse_vector_values": """
typedef int v4si __attribute__((vector_size(16)));
int main(void) {
  v4si a = {1, 2, 3, 4}, b = {4, 3, 2, 1};
  v4si c = a + b;
  return c[0]!=5 || c[1]!=5 || c[2]!=5 || c[3]!=5;
}
""",
    "atomic_read_modify_write": """
int main(void) {
  int counter = 40;
  int old = __atomic_fetch_add(&counter, 2, __ATOMIC_SEQ_CST);
  return old != 40 || counter != 42;
}
""",
    "seven_argument_abi": """
long sum7(long a,long b,long c,long d,long e,long f,long g) {
  return a+b+c+d+e+f+g;
}
int main(void) { return sum7(1,2,3,4,5,6,7) != 28; }
""",
}

class ExecutableIR(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="nova-executable-ir-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def program(self, name, source, level):
        clang = shutil.which("clang-18")
        self.assertIsNotNone(clang, "clang-18 required to generate LLVM IR")
        c = self.root / f"{name}.c"
        ir = self.root / f"{name}.O{level}.ll"
        obj = self.root / f"{name}.O{level}.o"
        exe = self.root / f"{name}.O{level}"
        c.write_text(source, encoding="utf-8")
        # Exact target triple; include both O0 alloca-heavy and O2 optimized IR.
        commands = [
            [clang, "-target", "x86_64-unknown-linux-gnu", "-std=c11",
             f"-O{level}", "-S", "-emit-llvm", str(c), "-o", str(ir)],
            [str(BACKEND), "-i", str(ir), "-o", str(obj), "--opt", str(level)],
            [clang, "-fuse-ld=lld", "-no-pie", str(obj), "-o", str(exe)],
        ]
        for cmd in commands:
            p = subprocess.run(cmd, capture_output=True, text=True, timeout=60)
            self.assertEqual(p.returncode, 0, f"command: {cmd}\n{p.stderr}")
        p = subprocess.run([str(exe)], capture_output=True, text=True, timeout=10)
        self.assertEqual(p.returncode, 0, f"{name}, O{level}, exit {p.returncode}: {p.stderr}")

def make_case(name, code, level):
    def test(self):
        self.program(name, code, level)
    test.__name__ = f"test_{name}_O{level}"
    return test

for _name, _code in CASES.items():
    for _level in (0, 2):
        setattr(ExecutableIR, f"test_{_name}_O{_level}",
                make_case(_name, _code, _level))

if __name__ == "__main__":
    if BACKEND is None:
        raise SystemExit("usage: test_programs.py /path/to/nova-llvm-backend")
    unittest.main(verbosity=2)
