#!/usr/bin/env python3
"""Broader executable kernel matrix for NVC and C++.

Each case is a semantic translation of the same small kernel.  The harness
checks a 97-input matrix, then times a call loop in the final executable.  NVC
objects use the full middle-end pass set and the optional LLVM-18 backend.

This suite deliberately covers arithmetic, loops, branches, arrays, strings,
classes, inheritance, references, match, recursion, and calls.  It is a
measurement and regression tool, not a claim that every Nova feature has a
Clang-equivalent program.
"""
import argparse
import hashlib
import json
import pathlib
import platform
import statistics
import subprocess
import sys

TARGET = 'x86_64-unknown-linux-gnu'
PASSES = ['mem2reg', 'sroa', 'instcombine', 'simplifycfg', 'sccp', 'gvn',
          'dce', 'licm', 'indvars', 'loop-unroll', 'reassociate', 'inline',
          'function-attrs', 'ipsccp', 'globalopt', 'globaldce',
          'strip-dead-prototypes', 'verify']
ITER = 64


def nova_source(name):
    if name == 'arith_chain':
        return '''function entry(n: int) -> int { return ((n + 3) * 7 - 5) / 2; }\n'''
    if name == 'nested_loop':
        return '''function entry(n: int) -> int {
 let s = 0;
 for i in range(8) { for j in range(8) { s = s + i * j; } }
 return s + n;
}
'''
    if name == 'countdown':
        return '''function entry(n: int) -> int {
 let s = 0;
 for i in range(16, 0, -1) { s = s + i; }
 return s + n;
}
'''
    if name == 'array_write':
        return '''function entry(n: int) -> int {
 let a: array[int | 16] = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
 for i in range(16) { a[i] = i + n; }
 let s = 0;
 for i in range(16) { s = s + a[i]; }
 return s;
}
'''
    if name == 'strings':
        return '''function entry(n: int) -> int {
 let s = "hello world abc";
 let total = 0;
 for i in range(64) { total = total + int(s[(i + n) % 15]) + s.length(); }
 return total;
}
'''
    if name == 'class_fields':
        return '''class point {
 private { x: int; y: int; }
 public {
  function __constructor__($x: int, $y: int) { x = $x; y = $y; }
  function sum() -> int { return x + y; }
 }
}
function entry(n: int) -> int {
 let total = 0;
 for i in range(64) { let p = point(n + i, i); total = total + p.sum(); }
 return total;
}
'''
    if name == 'class_virtual':
        return '''class base {
 public {
  function __constructor__() {}
  function value() -> int { return 1; }
 }
}
class derived <- public base {
 public {
  function __constructor__() { super.__constructor__(); }
  override function value() -> int { return 2; }
 }
}
function entry(n: int) -> int {
 let b: base = derived();
 return b.value() + n;
}
'''
    if name == 'references':
        return '''private function bump(x: &int) -> void { x = x + 1; }
function entry(n: int) -> int {
 let a = n;
 for i in range(64) { bump(a); }
 return a;
}
'''
    if name == 'match':
        cases = ' '.join(f'{i} => {{ total = total + {i * 3 + 1}; }}' for i in range(8))
        return f'''function entry(n: int) -> int {{
 let total = 0;
 for i in range(64) {{
  match (i + n) % 8 {{
   {cases}
   else => {{ total = total - 1; }}
  }}
 }}
 return total;
}}
'''
    if name == 'recursion':
        return '''function fib(n: int) -> int {
 if n < 2 { return n; }
 return fib(n - 1) + fib(n - 2);
}
function entry(n: int) -> int { return fib(10) + n; }
'''
    if name == 'call_chain':
        parts = ['''private function h0(x: int) -> int { return x + 1; }\n''']
        value = 'x'
        for i in range(1, 8):
            parts.append(f'''private function h{i}(x: int) -> int {{ return h{i-1}(x) + 1; }}\n''')
        return ''.join(parts) + '''function entry(n: int) -> int { return h7(n); }\n'''
    if name == 'array_sum':
        return '''function entry(n: int) -> int {
 let a: array[int | 8] = [1, 2, 3, 4, 5, 6, 7, 8];
 let s = 0;
 for i in range(8) { s = s + a[i]; }
 return s + n;
}
'''
    if name == 'array_iter':
        return '''function entry(n: int) -> int {
 let a: array[int | 8] = [1, 2, 3, 4, 5, 6, 7, 8];
 let s = 0;
 for e in a { s = s + e; }
 return s + n;
}
'''
    if name == 'string_slice':
        return '''function entry(n: int) -> int {
 let s = "abcdefghij";
 let v = s[1:5];
 return int(v[0]) + int(v[3]) + v.length() + n;
}
'''
    if name == 'class_virtual_loop':
        return '''class base {
 public {
  function __constructor__() {}
  function value() -> int { return 1; }
 }
}
class derived <- public base {
 public {
  function __constructor__() { super.__constructor__(); }
  override function value() -> int { return 2; }
 }
}
function entry(n: int) -> int {
 let b: base = derived();
 let total = 0;
 for i in range(64) { total = total + b.value(); }
 return total + n;
}
'''
    if name == 'reference_swap':
        return '''private function swap2(a: &int, b: &int) -> void {
 let t = a; a = b; b = t;
}
function entry(n: int) -> int {
 let x = n; let y = n + 7;
 for i in range(32) { swap2(x, y); }
 return x * 100 + y;
}
'''
    if name == 'branch_chain':
        body = 'let s = 0; ' + ''.join(f'if n > {i} {{ s = s + 1; }} ' for i in range(16)) + 'return s;'
        return f'function entry(n: int) -> int {{ {body} }}\n'
    if name == 'gcd':
        return '''function entry(n: int) -> int {
 let a = n + 100; let b = 84;
 while b <> 0 { a, b = b, a % b; }
 return a;
}
'''
    raise ValueError(name)


def cpp_source(name):
    noinline = '__attribute__((noinline)) '
    if name == 'arith_chain':
        return '''extern "C" int entry(int n) { return ((n + 3) * 7 - 5) / 2; }\n'''
    if name == 'nested_loop':
        return f'''extern "C" int entry(int n) {{
 int s = 0;
 for (int i = 0; i < 8; ++i) for (int j = 0; j < 8; ++j) s += i * j;
 return s + n;
}}\n'''
    if name == 'countdown':
        return f'''extern "C" int entry(int n) {{
 int s = 0; for (int i = 16; i > 0; --i) s += i; return s + n;
}}\n'''
    if name == 'array_write':
        return f'''extern "C" int entry(int n) {{
 int a[16] = {{0}};
 for (int i = 0; i < 16; ++i) a[i] = i + n;
 int s = 0; for (int i = 0; i < 16; ++i) s += a[i]; return s;
}}\n'''
    if name == 'strings':
        return f'''#include <string>
extern "C" int entry(int n) {{
 std::string s = "hello world abc"; int total = 0;
 for (int i = 0; i < 64; ++i) total += static_cast<unsigned char>(s[(i + n) % 15]) + static_cast<int>(s.size());
 return total;
}}\n'''
    if name == 'class_fields':
        return f'''class point {{
 int x, y;
 public:
 {noinline}explicit point(int a, int b): x(a), y(b) {{}}
 {noinline}int sum() const {{ return x + y; }}
}};
extern "C" int entry(int n) {{
 int total = 0;
 for (int i = 0; i < 64; ++i) {{ point p(n + i, i); total += p.sum(); }}
 return total;
}}\n'''
    if name == 'class_virtual':
        return f'''class base {{ public: virtual ~base() = default; virtual int value() const {{ return 1; }} }};
class derived : public base {{ public: int value() const override {{ return 2; }} }};
extern "C" int entry(int n) {{ derived d; base& b = d; return b.value() + n; }}\n'''
    if name == 'references':
        return f'''{noinline}static void bump(int& x) {{ ++x; }}
extern "C" int entry(int n) {{ int a = n; for (int i = 0; i < 64; ++i) bump(a); return a; }}\n'''
    if name == 'match':
        return f'''extern "C" int entry(int n) {{
 int total = 0;
 for (int i = 0; i < 64; ++i) {{
  switch ((i + n) % 8) {{
   case 0: total += 1; break; case 1: total += 4; break;
   case 2: total += 7; break; case 3: total += 10; break;
   case 4: total += 13; break; case 5: total += 16; break;
   case 6: total += 19; break; case 7: total += 22; break;
   default: total -= 1;
  }}
 }}
 return total;
}}\n'''
    if name == 'recursion':
        return '''static int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
extern "C" int entry(int n) { return fib(10) + n; }\n'''
    if name == 'call_chain':
        parts = [f'{noinline}static int h0(int x) {{ return x + 1; }}\n']
        for i in range(1, 8):
            parts.append(f'{noinline}static int h{i}(int x) {{ return h{i-1}(x) + 1; }}\n')
        return ''.join(parts) + 'extern "C" int entry(int n) { return h7(n); }\n'
    if name == 'array_sum':
        return '''extern "C" int entry(int n) {
 int a[8] = {1,2,3,4,5,6,7,8}; int s = 0;
 for (int i = 0; i < 8; ++i) s += a[i]; return s + n;
}
'''
    if name == 'array_iter':
        return '''extern "C" int entry(int n) {
 int a[8] = {1,2,3,4,5,6,7,8}; int s = 0;
 for (int v : a) s += v; return s + n;
}
'''
    if name == 'string_slice':
        return '''#include <string>
extern "C" int entry(int n) {
 std::string s = "abcdefghij"; std::string v = s.substr(1, 4);
 return static_cast<unsigned char>(v[0]) + static_cast<unsigned char>(v[3]) + static_cast<int>(v.size()) + n;
}
'''
    if name == 'class_virtual_loop':
        return '''class base { public: virtual ~base() = default; virtual int value() const { return 1; } };
class derived : public base { public: int value() const override { return 2; } };
extern "C" int entry(int n) { derived d; base& b = d; int total = 0; for (int i = 0; i < 64; ++i) total += b.value(); return total + n; }
'''
    if name == 'reference_swap':
        return noinline + '''static void swap2(int& a, int& b) { int t = a; a = b; b = t; }
extern "C" int entry(int n) { int x = n, y = n + 7; for (int i = 0; i < 32; ++i) swap2(x, y); return x * 100 + y; }
'''
    if name == 'branch_chain':
        body = 'int s = 0; ' + ''.join(f'if (n > {i}) ++s; ' for i in range(16)) + 'return s;'
        return f'extern "C" int entry(int n) {{ {body} }}\n'
    if name == 'gcd':
        return '''extern "C" int entry(int n) {
 int a = n + 100, b = 84; while (b != 0) { int t = b; b = a % b; a = t; } return a;
}
'''
    raise ValueError(name)


def harness(symbol, calls):
    return f'''#include <chrono>
#include <cstdint>
#include <iostream>
extern "C" int nova_entry(int) __asm__("{symbol}");
int main() {{
 std::int64_t expected = 0;
 for (int i = 0; i < {calls}; ++i) expected += nova_entry(i % 97);
 std::int64_t actual = 0;
 const auto start = std::chrono::steady_clock::now();
 for (int i = 0; i < {calls}; ++i) {{ volatile int input = i % 97; actual += nova_entry(input); }}
 const auto stop = std::chrono::steady_clock::now();
 if (actual != expected) return 3;
 std::cout << std::chrono::duration_cast<std::chrono::nanoseconds>(stop - start).count() << " " << actual << "\\n";
}}\n'''


def run(command, timeout=180):
    result = subprocess.run([str(x) for x in command], capture_output=True, text=True, timeout=timeout)
    if result.returncode:
        raise RuntimeError(f'{command[0]} failed ({result.returncode}):\n{result.stdout}\n{result.stderr}')
    return result.stdout.strip()


def digest(path):
    return hashlib.sha256(pathlib.Path(path).read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--compiler', default='build/clang-release/nvc')
    parser.add_argument('--backend', default='build/backend-llvm18/nova-llvm-backend')
    parser.add_argument('--runtime', default='build/clang-release/runtime/libnova_runtime.a')
    parser.add_argument('--clang', default='clang++')
    parser.add_argument('--gcc', default='g++')
    parser.add_argument('--output', default='build/benchmark-runtime-suite')
    parser.add_argument('--calls', type=int, default=20000)
    parser.add_argument('--iterations', type=int, default=5)
    parser.add_argument('--warmup', type=int, default=1)
    parser.add_argument('--cpp-opt', default='-O2')
    parser.add_argument('--kernels', default='arith_chain,nested_loop,countdown,array_write,array_sum,array_iter,strings,string_slice,class_fields,class_virtual,class_virtual_loop,references,reference_swap,match,branch_chain,recursion,gcd,call_chain')
    args = parser.parse_args()
    names = [x.strip() for x in args.kernels.split(',') if x.strip()]
    output = pathlib.Path(args.output); output.mkdir(parents=True, exist_ok=True)
    root = pathlib.Path(__file__).resolve().parents[1]
    report = {'schema': 1, 'scope': 'executable kernel matrix; NVC full passes + LLVM backend; C++ O2',
              'host': platform.platform(), 'target': TARGET,
              'compiler_sha256': digest(args.compiler), 'backend_sha256': digest(args.backend),
              'runtime_sha256': digest(args.runtime), 'calls_per_run': args.calls,
              'iterations': args.iterations, 'warmup': args.warmup, 'passes': PASSES,
              'kernels': names, 'cases': []}
    for name in names:
        case = output / name; case.mkdir(exist_ok=True)
        nova = case / (name + '.nova'); cpp = case / (name + '.cpp')
        nova.write_text(nova_source(name)); cpp.write_text(cpp_source(name))
        ir = case / 'nvc.ll'; manifest = case / 'nvc.json'; nvc_obj = case / 'nvc.o'
        run([args.compiler, '--target', TARGET, '--manifest', manifest, '-o', ir,
             *sum((['--pass', p] for p in PASSES), []), nova])
        exports = json.loads(manifest.read_text())
        symbols = [x['symbol'] for x in exports['exports']
                   if x.get('signature') == 'i32(i32)' and 'entry' in x['symbol']]
        if len(symbols) != 1:
            raise RuntimeError(f'{name}: expected one i32(i32) entry export, got {symbols}')
        run([args.compiler, '--target', TARGET, '--emit=obj', '--backend', args.backend,
             '--backend-opt', '2', '-o', nvc_obj, *sum((['--pass', p] for p in PASSES), []), nova])
        variants = [('nvc', nvc_obj, symbols[0], args.clang, [args.runtime])]
        for label, compiler in [('clang', args.clang), ('gcc', args.gcc)]:
            obj = case / (label + '.o')
            run([compiler, args.cpp_opt, '-std=c++17', '-c', cpp, '-o', obj])
            variants.append((label, obj, None, compiler, []))
        checksums = set()
        seen = {}
        for label, obj, symbol, linker, extra in variants:
            text = harness(symbol or 'entry', args.calls)
            harness_src = case / (label + '.harness.cpp'); harness_obj = case / (label + '.harness.o')
            exe = case / (label + '.bench')
            harness_src.write_text(text)
            run([args.clang, '-O0', '-std=c++17', '-c', harness_src, '-o', harness_obj])
            run([linker, harness_obj, obj, *extra, '-no-pie', '-o', exe])
            first = run([exe]).split()
            if len(first) != 2:
                raise RuntimeError(f'{name}/{label}: malformed output {first}')
            elapsed, checksum = int(first[0]), int(first[1])
            checksums.add(checksum)
            runtime = []
            for _ in range(args.warmup):
                run([exe])
            for _ in range(args.iterations):
                runtime.append(int(run([exe]).split()[0]))
            seen[label] = {'compiler': label, 'object_bytes': obj.stat().st_size,
                           'runtime_samples_ns': runtime,
                           'runtime_median_ns': statistics.median(runtime),
                           'checksum': checksum}
            print(f'{name}/{label}: checksum={checksum} run={statistics.median(runtime):.0f} ns', flush=True)
        if len(checksums) != 1:
            raise RuntimeError(f'{name}: checksum mismatch {checksums}')
        report['cases'].append({'name': name, 'checksum': next(iter(checksums)),
                                'source_bytes': nova.stat().st_size, 'variants': seen})
    (output / 'results.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'Runtime suite complete: {output / "results.json"}')


if __name__ == '__main__':
    main()
