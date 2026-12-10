#!/usr/bin/env python3
"""Runtime efficiency for generated executables: feature kernels vs Clang/GCC.

Each kernel is written twice from one parameterized description: a Nova
`entry(int)` and a C++ `entry(int)`. The harness checks both against an
independent formula, then measures a call loop in the final executable.

NVC is compiled to a native object with `nvc --emit=obj` (no Python bridge) and
linked with the repository Runtime; Clang/GCC use `-O2`. The test Runtime is a
first-party test implementation, not the production Runtime.
"""
import argparse
import hashlib
import json
import pathlib
import platform
import statistics
import subprocess
import sys
import time

PASSES = ['mem2reg', 'sroa', 'instcombine', 'simplifycfg', 'sccp', 'gvn', 'dce', 'licm', 'indvars', 'loop-unroll', 'reassociate', 'inline', 'function-attrs', 'ipsccp', 'globalopt', 'globaldce', 'strip-dead-prototypes', 'verify']
TARGET = 'x86_64-unknown-linux-gnu'
ARRAY = [i % 9 + 1 for i in range(16)]
STRING = 'hello world abc'
ITER = 64


def nova_source(name):
    if name == 'arrays':
        values = ', '.join(str(v) for v in ARRAY)
        return f'''function entry(n: int) -> int {{
 let a: array[int | 16] = [{values}];
 let total = 0;
 for i in range({ITER}) {{ total = total + a[(i + n) % 16]; }}
 return total;
}}
'''
    if name == 'strings':
        return f'''function entry(n: int) -> int {{
 let s = "{STRING}";
 let total = 0;
 for i in range({ITER}) {{ total = total + int(s[(i + n) % {len(STRING)}]) + s.length(); }}
 return total;
}}
'''
    if name == 'classes':
        return f'''class point {{
 private {{ x: int; y: int; }}
 public {{
  function __constructor__($x: int, $y: int) {{ x = $x; y = $y; }}
  function sum() -> int {{ return x + y; }}
 }}
}}
function entry(n: int) -> int {{
 let total = 0;
 for i in range({ITER}) {{ let p = point(n + i, i); total = total + p.sum(); }}
 return total;
}}
'''
    if name == 'references':
        return f'''private function bump(x: &int) -> void {{ x = x + 1; }}
function entry(n: int) -> int {{
 let a = n;
 for i in range({ITER}) {{ bump(a); }}
 return a;
}}
'''
    if name == 'match':
        body = ' '.join(f'{i} => {{ total = total + {i * 3 + 1}; }}' for i in range(8))
        return f'''function entry(n: int) -> int {{
 let total = 0;
 for i in range({ITER}) {{
  match (i + n) % 8 {{
   {body}
   else => {{ total = total - 1; }}
  }}
 }}
 return total;
}}
'''
    raise ValueError(name)


def cpp_source(name, opaque=False):
    if name == 'arrays':
        values = ', '.join(str(v) for v in ARRAY)
        return f'''extern "C" int entry(int n) {{
 int a[16] = {{{values}}};
 int total = 0;
 for (int i = 0; i < {ITER}; ++i) total += a[(i + n) % 16];
 return total;
}}
'''
    if name == 'strings':
        return f'''#include <string>
extern "C" int entry(int n) {{
 std::string s = "{STRING}";
 int total = 0;
 for (int i = 0; i < {ITER}; ++i) total += static_cast<unsigned char>(s[(i + n) % {len(STRING)}]) + static_cast<int>(s.size());
 return total;
}}
'''
    if name == 'classes':
        attribute = '__attribute__((noinline)) ' if opaque else ''
        return f'''class point {{
 int x, y;
 public:
 {attribute}explicit point(int a, int b): x(a), y(b) {{}}
 {attribute}int sum() const {{ return x + y; }}
}};
extern "C" int entry(int n) {{
 int total = 0;
 for (int i = 0; i < {ITER}; ++i) {{ point p(n + i, i); total += p.sum(); }}
 return total;
}}
'''
    if name == 'references':
        attribute = '__attribute__((noinline)) ' if opaque else ''
        return f'''{attribute}static void bump(int& x) {{ ++x; }}
extern "C" int entry(int n) {{
 int a = n;
 for (int i = 0; i < {ITER}; ++i) bump(a);
 return a;
}}
'''
    if name == 'match':
        cases = ' '.join(f'case {i}: total += {i * 3 + 1}; break;' for i in range(8))
        return f'''extern "C" int entry(int n) {{
 int total = 0;
 for (int i = 0; i < {ITER}; ++i) {{
  switch ((i + n) % 8) {{ {cases} default: total -= 1; }}
 }}
 return total;
}}
'''
    raise ValueError(name)


def reference_cpp(name):
    if name == 'arrays':
        values = ', '.join(str(v) for v in ARRAY)
        return f'''static int ref(int n) {{
 int a[16] = {{{values}}}; int total = 0;
 for (int i = 0; i < {ITER}; ++i) total += a[(i + n) % 16];
 return total;
}}'''
    if name == 'strings':
        return f'''static int ref(int n) {{
 const char* s = "{STRING}"; int total = 0;
 for (int i = 0; i < {ITER}; ++i) total += static_cast<unsigned char>(s[(i + n) % {len(STRING)}]) + {len(STRING)};
 return total;
}}'''
    if name == 'classes':
        return f'''static int ref(int n) {{
 int total = 0;
 for (int i = 0; i < {ITER}; ++i) total += (n + i) + i;
 return total;
}}'''
    if name == 'references':
        return f'''static int ref(int n) {{ return n + {ITER}; }}'''
    if name == 'match':
        return f'''static int ref(int n) {{
 int total = 0;
 for (int i = 0; i < {ITER}; ++i) total += ((i + n) % 8) * 3 + 1;
 return total;
}}'''
    raise ValueError(name)


def harness(name, calls):
    return f'''#include <chrono>
#include <cstdint>
#include <iostream>
extern "C" int nova_entry(int) __asm__("__NVC_SYMBOL__");
{reference_cpp(name)}
int main() {{
 for (int n = 0; n <= 96; ++n) if (nova_entry(n) != ref(n)) return 2;
 std::int64_t expected = 0;
 for (int i = 0; i < {calls}; ++i) expected += ref(i % 97);
 std::int64_t actual = 0;
 const auto start = std::chrono::steady_clock::now();
 for (int i = 0; i < {calls}; ++i) {{ volatile int input = i % 97; actual += nova_entry(input); }}
 const auto stop = std::chrono::steady_clock::now();
 if (actual != expected) return 3;
 std::cout << std::chrono::duration_cast<std::chrono::nanoseconds>(stop - start).count() << " " << actual << "\\n";
}}
'''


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
    parser.add_argument('--output', default='build/benchmark-runtime-features')
    parser.add_argument('--calls', type=int, default=20000)
    parser.add_argument('--iterations', type=int, default=7)
    parser.add_argument('--warmup', type=int, default=2)
    parser.add_argument('--backend-opt', type=int, choices=range(4), default=2)
    parser.add_argument('--cpp-opt', default='-O2', help='C++ optimization flag (e.g. -O2 or -O3)')
    parser.add_argument('--kernels', default='arrays,strings,classes,references,match')
    parser.add_argument('--opaque', action='store_true', help='also build noinline C++ variants at call boundaries')
    args = parser.parse_args()
    names = [x.strip() for x in args.kernels.split(',') if x.strip()]
    output = pathlib.Path(args.output)
    output.mkdir(parents=True, exist_ok=True)
    root = pathlib.Path(__file__).resolve().parents[1]
    report = {'schema': 1, 'scope': 'final executable call-loop time; test Runtime; C++ -O3',
              'host': platform.platform(), 'target': TARGET,
              'compiler': str(pathlib.Path(args.compiler).resolve()),
              'compiler_sha256': digest(args.compiler), 'backend_sha256': digest(args.backend),
              'runtime_sha256': digest(args.runtime), 'backend_optimization': args.backend_opt,
              'cpp_optimization': args.cpp_opt, 'opaque_variants': args.opaque,
              'calls_per_run': args.calls, 'iterations': args.iterations, 'warmup': args.warmup,
              'passes': PASSES, 'kernels': names, 'cases': []}
    for name in names:
        case = output / name
        case.mkdir(exist_ok=True)
        nova = case / (name + '.nova'); cpp = case / (name + '.cpp')
        nova.write_text(nova_source(name)); cpp.write_text(cpp_source(name))
        # Native NVC object. IR is also emitted to obtain the exported symbol.
        ir = case / 'nvc.ll'; manifest = case / 'nvc.json'; nvc_obj = case / 'nvc.o'
        run([args.compiler, '--target', TARGET, '--manifest', manifest, '-o', ir,
             *sum((['--pass', p] for p in PASSES), []), nova])
        exports = json.loads(manifest.read_text())
        symbols = [x['symbol'] for x in exports['exports'] if x.get('signature') == 'i32(i32)']
        if len(symbols) != 1:
            raise RuntimeError(f'{name}: expected one i32(i32) export, got {symbols}')
        run([args.compiler, '--target', TARGET, '--emit=obj', '--backend', args.backend,
             '--backend-opt', str(args.backend_opt), '-o', nvc_obj,
             *sum((['--pass', p] for p in PASSES), []), nova])
        variants = [('nvc', nvc_obj, symbols[0], args.clang, [args.runtime])]
        for label, compiler in [('clang', args.clang), ('gcc', args.gcc)]:
            obj = case / (label + '.o')
            run([compiler, args.cpp_opt, '-std=c++17', '-c', cpp, '-o', obj])
            variants.append((label, obj, None, compiler, []))
            if args.opaque:
                opaque_src = case / (label + '.opaque.cpp')
                opaque_obj = case / (label + '.opaque.o')
                opaque_src.write_text(cpp_source(name, opaque=True))
                run([compiler, args.cpp_opt, '-std=c++17', '-c', opaque_src, '-o', opaque_obj])
                variants.append((label + '-opaque', opaque_obj, None, compiler, []))
        checksums = set()
        case_variants = {}
        for label, obj, symbol, linker, extra in variants:
            text = harness(name, args.calls).replace('__NVC_SYMBOL__', symbol or 'entry')
            harness_src = case / (label + '.harness.cpp'); harness_obj = case / (label + '.harness.o')
            exe = case / (label + '.bench')
            harness_src.write_text(text)
            run([args.clang, '-O0', '-std=c++17', '-c', harness_src, '-o', harness_obj])
            run([linker, harness_obj, obj, *extra, '-no-pie', '-o', exe])
            first = run([exe]).split()
            if len(first) != 2: raise RuntimeError(f'{name}/{label}: bad output {first}')
            elapsed, checksum = int(first[0]), int(first[1])
            checksums.add(checksum)
            runtime = []
            for _ in range(args.warmup): run([exe])
            for _ in range(args.iterations): runtime.append(int(run([exe]).split()[0]))
            case_variants[label] = {'compiler': label, 'object_bytes': obj.stat().st_size,
                                    'runtime_samples_ns': runtime,
                                    'runtime_median_ns': statistics.median(runtime),
                                    'checksum': checksum}
            print(f'{name}/{label}: checksum={checksum} run={statistics.median(runtime):.0f} ns', flush=True)
        if len(checksums) != 1: raise RuntimeError(f'{name}: checksum mismatch {checksums}')
        report['cases'].append({'name': name, 'checksum': next(iter(checksums)),
                                'source_bytes': nova.stat().st_size,
                                'variants': case_variants})
    (output / 'results.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'Runtime feature benchmark complete: {output / "results.json"}')


if __name__ == '__main__':
    main()
