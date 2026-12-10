#!/usr/bin/env python3
"""Compare equivalent Nova and C++ kernels with NVC, Clang and GCC."""
import argparse
import hashlib
import json
import os
import pathlib
import platform
import statistics
import subprocess
import sys
import time

from kernels import NAMES, reference, source

PASSES = ['mem2reg', 'instcombine', 'simplifycfg', 'sccp', 'gvn', 'dce', 'verify']
TARGET = 'x86_64-unknown-linux-gnu'


def run(command, timeout=120):
    result = subprocess.run([str(x) for x in command], capture_output=True, text=True, timeout=timeout)
    if result.returncode:
        raise RuntimeError(f'{command[0]} failed ({result.returncode}):\n{result.stdout}\n{result.stderr}')
    return result.stdout.strip()


def digest(path):
    return hashlib.sha256(pathlib.Path(path).read_bytes()).hexdigest()


def cpp_kernel(name, size):
    if name == 'range_sum':
        body = 'int sum=0; for(int i=0;i<n;++i) sum+=i; return sum;'
    elif name == 'branch_chain':
        body = 'int sum=0; ' + ''.join(f'if(n>{i}) ++sum; ' for i in range(size)) + 'return sum;'
    elif name == 'call_chain':
        value = 'n'
        for _ in range(size):
            value = f'helper({value})'
        return ('#include <cstdint>\n'
                '__attribute__((noinline)) static int helper(int x){return x+1;}\n'
                '__attribute__((noinline,used)) extern "C" int entry(int n){return ' + value + ';}\n')
    else:
        raise ValueError(name)
    return '#include <cstdint>\n__attribute__((noinline,used)) extern "C" int entry(int n){' + body + '}\n'


def harness(symbol, name, size, calls):
    symbol = symbol or 'entry'
    alias = f'extern "C" int nova_entry(int) __asm__("{symbol}");'
    formula = reference(name, size)
    return f'''#include <chrono>
#include <cstdint>
#include <iostream>
{alias}
static int ref(int n){{{formula}}}
int main(){{
  for(int n=0;n<=96;++n) if(nova_entry(n)!=ref(n)) return 2;
  std::int64_t expected=0;
  for(int i=0;i<{calls};++i) expected+=ref(i%97);
  std::int64_t actual=0;
  const auto start=std::chrono::steady_clock::now();
  for(int i=0;i<{calls};++i){{volatile int input=i%97; actual+=nova_entry(input);}}
  const auto stop=std::chrono::steady_clock::now();
  if(actual!=expected) return 3;
  std::cout<<std::chrono::duration_cast<std::chrono::nanoseconds>(stop-start).count()<<" "<<actual<<"\\n";
}}\n'''


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--compiler', required=True, type=pathlib.Path, help='Release NVC executable')
    p.add_argument('--backend', required=True, type=pathlib.Path, help='Nova LLVM 18 backend executable')
    p.add_argument('--llvm-bin', required=True, type=pathlib.Path)
    p.add_argument('--clang', default='clang++')
    p.add_argument('--gcc', default='g++')
    p.add_argument('--runtime', type=pathlib.Path, default=pathlib.Path('build/clang-release/runtime/libnova_runtime.a'),
                   help='built nova_runtime-v1 static library')
    p.add_argument('--output', required=True, type=pathlib.Path)
    p.add_argument('--size', type=int, default=32)
    p.add_argument('--calls', type=int, default=10000)
    p.add_argument('--iterations', type=int, default=5)
    p.add_argument('--warmup', type=int, default=2)
    p.add_argument('--backend-opt', type=int, choices=range(4), default=2)
    p.add_argument('--cpp-opt', default='-O2', help='C++ optimization flag (e.g. -O2 or -O3)')
    args = p.parse_args()
    if not (1 <= args.size <= 96 and 1 <= args.calls <= 100000000 and 1 <= args.iterations <= 100 and 0 <= args.warmup <= 20):
        p.error('size=1..96, calls=1..100000000, iterations=1..100 and warmup=0..20 required')
    args.output.mkdir(parents=True, exist_ok=True)
    out = args.output.resolve()
    args.compiler = args.compiler.resolve()
    args.backend = args.backend.resolve()
    args.runtime = args.runtime.resolve()
    llvm = args.llvm_bin.resolve()
    root = pathlib.Path(__file__).resolve().parents[1]
    clang = run([args.clang, '--version']).splitlines()[0]
    gcc = run([args.gcc, '--version']).splitlines()[0]
    report = {
        'schema': 1,
        'scope': 'equivalent scalar Nova/C++ kernels; source-to-object compile time and native executable call-loop time',
        'host': platform.platform(), 'target': TARGET,
        'nvc_sha256': digest(args.compiler), 'nvc_revision': run(['git', '-C', root, 'rev-parse', 'HEAD']),
        'backend_sha256': digest(args.backend), 'runtime_path': str(args.runtime),
        'benchmark_script_sha256': digest(__file__), 'kernel_generator_sha256': digest(root/'benchmarks/kernels.py'),
        'logical_cpu_count': os.cpu_count(),
        'source_dirty': bool(run(['git', '-C', root, 'status', '--porcelain'])),
        'backend_version': run([args.backend, '--help']).splitlines()[0],
        'llvm_version': run([llvm/'llvm-config', '--version']),
        'clang': clang, 'gcc': gcc, 'passes': PASSES,
        'runtime_sha256': digest(args.runtime),
        'cpp_optimization': args.cpp_opt, 'backend_optimization': args.backend_opt,
        'warmup': args.warmup, 'iterations': args.iterations, 'calls_per_run': args.calls,
        'size_parameter': args.size,
        'notes': ['C++ is a semantic translation of the same bounded scalar kernels, not Nova source.',
                  'The kernels use small bounded inputs; call-loop timing includes each language’s function entry and runtime support costs.',
                  'Compile time includes compiler process startup and object emission; linking is excluded.',
                  'Runtime uses the same harness and call count; NVC links the repository nova_runtime-v1 library.',
                  'Optimization levels are each compiler family’s stated configuration and are not identical pass pipelines.'],
        'cases': []
    }

    for name in NAMES:
        case_dir = out/name
        case_dir.mkdir(exist_ok=True)
        nova_src = case_dir/(name+'.nova')
        nova_src.write_text(source(name, args.size))
        cpp_src = case_dir/(name+'.cpp')
        cpp_src.write_text(cpp_kernel(name, args.size))
        case = {'name': name, 'nova_source_sha256': digest(nova_src), 'cpp_source_sha256': digest(cpp_src), 'variants': {}}

        # NVC source-to-object path. Preserve each stage's separate command so
        # every measured sample includes the frontend, middle end and real backend.
        nvc_ir = case_dir/'nvc.ll'; manifest = case_dir/'nvc.json'; nvc_obj = case_dir/'nvc.o'
        nvc_commands = [
            [args.compiler, '--target', TARGET, '--manifest', manifest, '-o', nvc_ir, nova_src, *sum((['--pass', x] for x in PASSES), [])],
            [sys.executable, root/'tools/backend_bridge.py', '--backend', args.backend,
             '--input', nvc_ir, '--manifest', manifest, '--output', nvc_obj, '--emit', 'obj', '--opt', args.backend_opt],
        ]

        def compile_nvc():
            for command in nvc_commands:
                run(command)

        compile_nvc()
        exports = json.loads(manifest.read_text())['exports']
        symbols = [x['symbol'] for x in exports if x['signature'] == 'i32(i32)']
        if len(symbols) != 1:
            raise RuntimeError(f'{name}: expected one exported i32(i32) kernel, got {symbols}')
        variants = [('nvc', compile_nvc, nvc_obj, args.clang, symbols[0])]
        for label, compiler in [('clang', args.clang), ('gcc', args.gcc)]:
            obj = case_dir/(label+'.o')
            cmd = [compiler, args.cpp_opt, '-std=c++17', '-c', cpp_src, '-o', obj]
            variants.append((label, lambda cmd=cmd: run(cmd), obj, compiler, None))

        checksums = set()
        for label, compile_cmd, obj, linker, symbol in variants:
            compile_cmd()
            harness_src = case_dir/(label+'.harness.cpp')
            exe = case_dir/(label+'.bench')
            harness_src.write_text(harness(symbol, name, args.size, args.calls))
            harness_obj = case_dir/(label+'.harness.o')
            run([args.clang, '-O0', '-std=c++17', '-c', harness_src, '-o', harness_obj])
            link_items = [linker, harness_obj, obj]
            if label == 'nvc':
                link_items.append(args.runtime)
            run([*link_items, '-no-pie', '-o', exe])
            first = run([exe], timeout=120).split()
            if len(first) != 2:
                raise RuntimeError(f'{name}/{label}: malformed benchmark output {first}')
            elapsed, checksum = int(first[0]), int(first[1])
            checksums.add(checksum)
            runtime_ns = []
            for _ in range(args.warmup):
                run([exe], timeout=120)
            for _ in range(args.iterations):
                sample = run([exe], timeout=120).split()
                runtime_ns.append(int(sample[0]))
                if int(sample[1]) != checksum:
                    raise RuntimeError(f'{name}/{label}: checksum changed between runs')

            compile_times = []
            for index in range(args.warmup + args.iterations):
                start = time.perf_counter_ns()
                compile_cmd()
                duration = (time.perf_counter_ns() - start) / 1e6
                if index >= args.warmup:
                    compile_times.append(duration)
            case['variants'][label] = {
                'compiler': (run([linker, '--version']).splitlines()[0] if label != 'nvc' else report['backend_version']),
                'object_bytes': obj.stat().st_size,
                'compile_samples_ms': compile_times,
                'compile_median_ms': statistics.median(compile_times),
                'runtime_samples_ns': runtime_ns,
                'runtime_median_ns': statistics.median(runtime_ns),
                'checksum': checksum,
            }
            print(f'{name}/{label}: checksum={checksum}, compile={statistics.median(compile_times):.3f} ms, '
                  f'run={statistics.median(runtime_ns):.0f} ns', flush=True)
        if len(checksums) != 1:
            raise RuntimeError(f'{name}: compiler outputs disagree: {sorted(checksums)}')
        case['checksum'] = next(iter(checksums))
        case['cpp_reference_sha256'] = hashlib.sha256(cpp_kernel(name, args.size).encode()).hexdigest()
        report['cases'].append(case)

    result = out/'results.json'
    result.write_text(json.dumps(report, ensure_ascii=False, indent=2)+'\n')
    print(f'Compiler comparison complete: {result}')


if __name__ == '__main__':
    main()
