#!/usr/bin/env python3
"""Feature-scaling compile benchmark for NVC-only language constructs.

The Clang/GCC comparison in compile_scale.py is limited to workloads that can
be translated structurally to C++ without the reference compiler folding the
work away. This script measures the remaining Nova-only feature paths:

  * source -> IR with the documented seven-pass pipeline,
  * source -> IR without middle-end passes,
  * source -> object through the manifest bridge and LLVM 18 backend,
  * an in-process stage/pass profile from nvc-middle-bench.

It intentionally does not claim a Clang comparison for async/generators or
multi-module programs: there is no single C++ source with the same semantics.
"""
import argparse
import json
import pathlib
import re
import shutil
import statistics
import subprocess
import sys
import time

from compile_workloads import nova_source

PASSES = ['mem2reg', 'instcombine', 'simplifycfg', 'sccp', 'gvn', 'dce', 'verify']
TARGET = 'x86_64-unknown-linux-gnu'
DEFAULT_SIZES = {
    'arrays': (16, 64, 256),
    'strings': (8, 32, 128),
    'classes': (8, 32, 64),
    'references': (16, 64, 256),
    'match': (16, 64, 256),
    'async': (8, 32, 128),
    'generators': (8, 32, 128),
    'multi_module': (8, 32, 64),
}


def generated_sources(kind, size):
    if kind == 'async':
        lines = [f'async function a{i}(x: int) -> int {{ return x + {i + 1}; }}' for i in range(size)]
        lines.append('async function entry(n: int) -> int {')
        lines += [f' let t{i} = a{i}(n); let v{i} = await t{i};' for i in range(size)]
        lines.append(f' return v{size - 1}; }}')
        return {'case.nova': '\n'.join(lines) + '\n'}
    if kind == 'generators':
        lines = [f'async function g{i}(n: int) -> int {{ for j in range(n) {{ yield j + {i + 1}; }} }}'
                 for i in range(size)]
        lines.append('async function entry(n: int) -> int {')
        lines += [f' let s{i} = g{i}(n); let a{i} = 0; for e{i} in s{i} {{ a{i} = a{i} + e{i}; }}'
                  for i in range(size)]
        lines.append(f' return a{size - 1}; }}')
        return {'case.nova': '\n'.join(lines) + '\n'}
    if kind == 'multi_module':
        files = {'main.nova': 'function entry(n: int) -> int { let total = 0;' +
                 ''.join(f' total = total + m{i}::answer(n);' for i in range(size)) + ' return total; }\n'}
        for i in range(size):
            files[f'm{i}.nova'] = f'function answer(n: int) -> int {{ return n * {i % 7 + 1} + {i % 13}; }}\n'
        return files
    return {'case.nova': nova_source(kind, size)}


def ir_stats(path):
    text = path.read_text(errors='replace')
    blocks = instructions = 0
    for line in text.splitlines():
        if re.match(r'^[A-Za-z0-9_.]+:', line):
            blocks += 1
        elif line.startswith('  '):
            instructions += 1
    return {'blocks': blocks, 'instructions': instructions, 'bytes': path.stat().st_size}


def median_time(command, warmup, samples, timeout):
    values = []
    for index in range(warmup + samples):
        started = time.perf_counter()
        result = subprocess.run([str(item) for item in command], capture_output=True,
                                text=True, timeout=timeout)
        elapsed = (time.perf_counter() - started) * 1000.0
        if result.returncode:
            raise RuntimeError(f'command failed ({result.returncode}): {command}\n{result.stderr[-2000:]}')
        if index >= warmup:
            values.append(elapsed)
    return statistics.median(values), values


def profile(driver, kind, size, source, timeout, prefix=None):
    if not driver:
        return None
    command = [*(prefix or []), driver, '--source', source, '--case', kind, '--size', str(size),
               '--iterations', '3', '--warmup', '1']
    try:
        result = subprocess.run([str(item) for item in command], capture_output=True,
                                text=True, timeout=timeout)
    except subprocess.TimeoutExpired:
        return {'error': 'profile timeout'}
    if result.returncode:
        return {'error': result.stderr[-1000:]}
    try:
        return json.loads(result.stdout)
    except json.JSONDecodeError:
        return {'error': 'malformed profile output', 'stdout': result.stdout[-1000:]}


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--compiler', default='build/clang-release/nvc')
    parser.add_argument('--backend', default='build/backend-llvm18/nova-llvm-backend')
    parser.add_argument('--bridge', default='tools/backend_bridge.py')
    parser.add_argument('--profile-driver', default='build/clang-release/nvc-middle-bench')
    parser.add_argument('--output', default='build/benchmark-feature-scale')
    parser.add_argument('--features', default=','.join(DEFAULT_SIZES))
    parser.add_argument('--sizes', default='', help='override sizes for every feature, e.g. 8,32')
    parser.add_argument('--backend-opt', default='0', choices=['0', '1', '2', '3'])
    parser.add_argument('--cpu', type=int, default=2)
    parser.add_argument('--timeout', type=int, default=300)
    args = parser.parse_args()
    selected = [item.strip() for item in args.features.split(',') if item.strip()]
    unknown = [item for item in selected if item not in DEFAULT_SIZES]
    if unknown:
        parser.error('unknown features: ' + ', '.join(unknown))
    sizes = {kind: DEFAULT_SIZES[kind] for kind in selected}
    if args.sizes:
        override = tuple(int(item) for item in args.sizes.split(',') if item.strip())
        sizes = {kind: override for kind in selected}
    output = pathlib.Path(args.output)
    if output.exists():
        shutil.rmtree(output)
    output.mkdir(parents=True)
    prefix = ['taskset', '-c', str(args.cpu)] if args.cpu is not None else []
    report = {'schema': 1, 'scope': 'NVC-only feature scaling; no Clang/GCC row is implied',
              'features': {}, 'backend_opt': args.backend_opt, 'cpu': args.cpu,
              'compiler': str(pathlib.Path(args.compiler).resolve())}
    for kind in selected:
        feature = {'sizes': list(sizes[kind]), 'cases': []}
        for size in sizes[kind]:
            case_dir = output / f'{kind}_{size}'
            case_dir.mkdir()
            files = generated_sources(kind, size)
            for name, text in files.items():
                (case_dir / name).write_text(text, encoding='utf-8')
            sources = sorted(str(path) for path in case_dir.glob('*.nova'))
            ir = case_dir / 'nvc.ll'
            manifest = case_dir / 'nvc.json'
            object_file = case_dir / 'nvc.o'
            command = [*prefix, args.compiler, '--target', TARGET, '--manifest', str(manifest),
                       '-o', str(ir)]
            for name in PASSES:
                command.extend(['--pass', name])
            command.extend(sources)
            print(f'== {kind} size={size}', flush=True)
            ir_ms, ir_samples = median_time(command, 1, 3, args.timeout)
            no_pass = [*prefix, args.compiler, '--target', TARGET, '-o', str(case_dir / 'nvc-no-pass.ll'), *sources]
            no_pass_ms, _ = median_time(no_pass, 1, 1, args.timeout)
            object_command = [*prefix, sys.executable, args.bridge, '--backend', args.backend,
                              '--input', str(ir), '--manifest', str(manifest), '--output', str(object_file),
                              '--emit', 'obj', '--opt', args.backend_opt]
            object_ms, object_samples = median_time(object_command, 1, 1, args.timeout)
            case = {
                'kind': kind, 'size': size, 'source_bytes': sum(pathlib.Path(p).stat().st_size for p in sources),
                'files': len(sources),
                'nvc_ir_ms': ir_ms, 'nvc_ir_samples_ms': ir_samples, 'nvc_ir': ir_stats(ir),
                'nvc_no_pass_ms': no_pass_ms, 'nvc_object_ms': object_ms,
                'nvc_object_samples_ms': object_samples,
                'nvc_object_bytes': object_file.stat().st_size,
            }
            if kind != 'multi_module':
                case['profile'] = profile(args.profile_driver, kind, size, sources[0], args.timeout, prefix)
            feature['cases'].append(case)
            print(f'   source->IR {ir_ms:8.2f} ms  object {object_ms:8.2f} ms  IR {case["nvc_ir"]["bytes"]} B', flush=True)
        report['features'][kind] = feature
    (output / 'results.json').write_text(json.dumps(report, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    print(f'Feature benchmark complete: {output / "results.json"}')


if __name__ == '__main__':
    main()
