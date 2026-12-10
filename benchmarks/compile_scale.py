#!/usr/bin/env python3
"""Scaling compile-time benchmark: NVC versus Clang and GCC.

Measures the same generated algorithms in Nova and C++ and reports:

  * NVC source -> LLVM IR with the documented seven-pass pipeline (and the
    manifest that the CLI emits alongside a file output),
  * NVC source -> LLVM IR without middle-end passes,
  * NVC source -> x86-64 object through the manifest bridge and the actual
    LLVM 18 backend,
  * Clang -O0/-O2 source -> LLVM IR and -O2 source -> object,
  * GCC -O2 source -> object,
  * wall time, process CPU time and peak RSS,
  * an in-process stage/pass profile from nvc-middle-bench.

This is a compile-time benchmark.  Runtime behaviour is covered separately by
benchmarks/compare_compilers.py.
"""
import argparse
import glob
import hashlib
import json
import os
import platform
import re
import shlex
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from compile_workloads import DEFAULT_SIZES, KINDS, cpp_source, nova_source

PASSES = ['mem2reg', 'instcombine', 'simplifycfg', 'sccp', 'gvn', 'dce', 'verify']
TARGET = 'x86_64-unknown-linux-gnu'
GNU_TIME = '/usr/bin/time'


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def probe_cxx(base):
    """Return the command prefix that can compile and link a C++17 probe."""
    candidates = [[]]
    for directory in sorted(glob.glob('/usr/lib/gcc/*/*')):
        if Path(directory, 'libstdc++.so').exists():
            candidates.append(['--gcc-install-dir=' + directory])
    source = '#include <cstdint>\nint main(){return 0;}\n'
    with tempfile.TemporaryDirectory(prefix='nvc-cxx-probe-') as temporary:
        for extra in candidates:
            command = [base, *extra, '-std=c++17', '-x', 'c++', '-', '-o', str(Path(temporary, 'probe'))]
            try:
                result = subprocess.run(command, input=source, text=True,
                                        stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=60)
            except (OSError, subprocess.TimeoutExpired):
                continue
            if result.returncode == 0:
                return [base, *extra]
    raise SystemExit(f'{base} cannot compile a C++17 probe; pass --clang/--gcc explicitly')


def version(command):
    result = subprocess.run(command, capture_output=True, text=True, timeout=60)
    if result.returncode:
        raise SystemExit(f'{command[0]} failed: {result.stderr[:400]}')
    return result.stdout.splitlines()[0].strip()


def command_text(command):
    return shlex.join(str(item) for item in command)


def run_commands(commands, timeout):
    for argv, stdout_path in commands:
        if stdout_path:
            with open(stdout_path, 'wb') as output:
                result = subprocess.run([str(x) for x in argv], stdout=output,
                                        stderr=subprocess.PIPE, timeout=timeout)
        else:
            result = subprocess.run([str(x) for x in argv], stdout=subprocess.DEVNULL,
                                    stderr=subprocess.PIPE, timeout=timeout)
        if result.returncode:
            raise RuntimeError(f'{argv[0]} exited {result.returncode}:\n'
                               f'{result.stderr.decode("utf-8", "replace")[:2000]}')


def measure(commands, warmup, samples, timeout):
    values = []
    for index in range(warmup + samples):
        start = time.perf_counter_ns()
        run_commands(commands, timeout)
        elapsed = (time.perf_counter_ns() - start) / 1e6
        if index >= warmup:
            values.append(elapsed)
    return values


def peak_rss(commands, timeout):
    if not Path(GNU_TIME).exists():
        return None
    shell = ' && '.join(
        command_text(argv) + (f' > {shlex.quote(str(path))}' if path else '')
        for argv, path in commands)
    with tempfile.TemporaryDirectory(prefix='nvc-rss-') as temporary:
        stats = Path(temporary, 'stats.txt')
        result = subprocess.run([GNU_TIME, '-f', '%M %U %S', '-o', str(stats), 'sh', '-c', shell],
                                stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, timeout=timeout)
        if result.returncode:
            return None
        fields = stats.read_text().split()
    if len(fields) != 3:
        return None
    return {'peak_rss_kb': int(fields[0]),
            'user_ms': float(fields[1]) * 1000.0,
            'system_ms': float(fields[2]) * 1000.0}


def ir_stats(path):
    """Cheap structural counts for a textual LLVM IR product."""
    try:
        text = Path(path).read_text(errors='replace')
    except OSError:
        return None
    blocks = instructions = allocas = calls = 0
    for line in text.splitlines():
        if re.match(r'^[A-Za-z0-9_.]+:', line):
            blocks += 1
        elif line.startswith('  '):
            instructions += 1
            if ' alloca ' in line:
                allocas += 1
            if ' call ' in line or line.lstrip().startswith('call '):
                calls += 1
    return {'blocks': blocks, 'instructions': instructions,
            'allocas': allocas, 'calls': calls}


def choose_samples(calibration_ms):
    if calibration_ms >= 5000:
        return 1, 2
    if calibration_ms >= 1000:
        return 1, 3
    if calibration_ms >= 100:
        return 1, 4
    return 2, 5


def variants_for(case_dir, compiler, clang, gcc, bridge, backend, backend_opt,
                 nova_path, cpp_path):
    backend = str(backend)
    ir_path = case_dir / 'nvc.ll'
    manifest_path = case_dir / 'nvc.json'
    object_path = case_dir / 'nvc.o'
    no_pass_ir = case_dir / 'nvc-no-passes.ll'
    clang_ir_path = case_dir / 'clang.ll'
    clang_object = case_dir / 'clang.o'
    gcc_object = case_dir / 'gcc.o'
    pass_args = [item for name in PASSES for item in ('--pass', name)]
    variants = {}

    variants['nvc_ir'] = (
        [([*compiler, '--target', TARGET, '--manifest', manifest_path, '-o', ir_path,
           *pass_args, nova_path], None)],
        [ir_path, manifest_path])
    variants['nvc_ir_no_passes'] = (
        [([*compiler, '--target', TARGET, nova_path], no_pass_ir)],
        [no_pass_ir])
    variants['nvc_object'] = (
        [([*compiler, '--target', TARGET, '--manifest', manifest_path, '-o', ir_path,
           *pass_args, nova_path], None),
         ([sys.executable, bridge, '--backend', backend, '--input', ir_path,
           '--manifest', manifest_path, '--output', object_path, '--emit', 'obj',
           '--opt', str(backend_opt)], None)],
        [object_path])
    variants['nvc_object_native'] = (
        [([*compiler, '--target', TARGET, '--emit=obj', '--backend', backend,
           '--backend-opt', str(backend_opt), '-o', object_path, *pass_args, nova_path], None)],
        [object_path])
    variants['clang_ir_O0'] = (
        [([*clang, '-O0', '-std=c++17', '-S', '-emit-llvm', cpp_path, '-o', clang_ir_path], None)],
        [clang_ir_path])
    variants['clang_ir_O2'] = (
        [([*clang, '-O2', '-std=c++17', '-S', '-emit-llvm', cpp_path, '-o', clang_ir_path], None)],
        [clang_ir_path])
    variants['clang_object_O2'] = (
        [([*clang, '-O2', '-std=c++17', '-c', cpp_path, '-o', clang_object], None)],
        [clang_object])
    variants['gcc_object_O2'] = (
        [([*gcc, '-O2', '-std=c++17', '-c', cpp_path, '-o', gcc_object], None)],
        [gcc_object])
    return variants, ir_path, manifest_path


def profile_case(driver, kind, size, nova_path, case_dir, compiler_ms, timeout):
    if not driver or not Path(driver).exists():
        return None
    iterations = 1 if compiler_ms >= 1000 else 3
    warmup = 0 if compiler_ms >= 1000 else 1
    output = case_dir / 'profile'
    command = [driver, '--case', kind, '--size', str(size), '--source', nova_path,
               '--iterations', str(iterations), '--warmup', str(warmup),
               '--output', output]
    result = subprocess.run([str(x) for x in command], capture_output=True, text=True, timeout=timeout)
    if result.returncode:
        return {'error': result.stderr[-2000:]}
    try:
        return json.loads(result.stdout)
    except json.JSONDecodeError:
        return {'error': 'profile driver produced malformed JSON', 'stdout': result.stdout[-2000:]}


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--compiler', required=True, type=Path, help='Release nvc executable')
    parser.add_argument('--backend', type=Path, help='nova-llvm-backend executable')
    parser.add_argument('--bridge', type=Path, default=Path(__file__).resolve().parents[1] / 'tools/backend_bridge.py')
    parser.add_argument('--profile-driver', type=Path,
                        help='nvc-middle-bench (default: next to --compiler)')
    parser.add_argument('--clang', default='clang++')
    parser.add_argument('--gcc', default='g++')
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--kinds', default=','.join(KINDS))
    parser.add_argument('--sizes', default='',
                        help='override sizes for every kind, e.g. 8,32,128')
    parser.add_argument('--backend-opt', type=int, choices=range(4), default=2)
    parser.add_argument('--cpu', type=int, help='pin every compiler to this logical CPU')
    parser.add_argument('--timeout', type=int, default=900, help='per-command seconds')
    args = parser.parse_args()

    if not args.backend:
        parser.error('--backend is required')
    args.compiler = args.compiler.resolve()
    args.backend = args.backend.resolve()
    args.bridge = args.bridge.resolve()
    if not args.compiler.exists():
        parser.error(f'compiler not found: {args.compiler}')
    if not args.backend.exists():
        parser.error(f'backend not found: {args.backend}')
    if not args.bridge.exists():
        parser.error(f'bridge not found: {args.bridge}')
    if args.profile_driver is None:
        candidate = args.compiler.parent / 'nvc-middle-bench'
        args.profile_driver = candidate if candidate.exists() else None
    elif not args.profile_driver.exists():
        parser.error(f'profile driver not found: {args.profile_driver}')
    if platform.machine() != 'x86_64':
        parser.error('this benchmark targets x86_64-unknown-linux-gnu hosts')
    clang = probe_cxx(args.clang)
    gcc = probe_cxx(args.gcc)
    taskset = shutil.which('taskset') if args.cpu is not None else None
    if args.cpu is not None and not taskset:
        parser.error('--cpu requires taskset')

    def pin(prefix):
        return [taskset, '-c', str(args.cpu), *prefix] if taskset else list(prefix)

    compiler = pin([str(args.compiler)])
    backend = str(args.backend)
    clang = pin(clang)
    gcc = pin(gcc)

    args.output.mkdir(parents=True, exist_ok=True)
    output = args.output.resolve()
    root = Path(__file__).resolve().parents[1]
    selected = [item.strip() for item in args.kinds.split(',') if item.strip()]
    unknown = [item for item in selected if item not in KINDS]
    if unknown:
        parser.error('unknown workloads: ' + ','.join(unknown))
    sizes = {kind: DEFAULT_SIZES[kind] for kind in selected}
    if args.sizes:
        override = tuple(int(item) for item in args.sizes.split(',') if item.strip())
        sizes = {kind: override for kind in selected}

    cpu_model = ''
    try:
        for line in Path('/proc/cpuinfo').read_text().splitlines():
            if line.startswith('model name'):
                cpu_model = line.split(':', 1)[1].strip()
                break
    except OSError:
        pass

    report = {
        'schema': 1,
        'scope': 'compile time for generated Nova/C++ workloads; frontend, middle end, IR emission and object emission',
        'target': TARGET,
        'host': platform.platform(),
        'machine': platform.machine(),
        'cpu': cpu_model,
        'logical_cpus': os.cpu_count(),
        'pinned_cpu': args.cpu,
        'compiler': str(args.compiler),
        'compiler_sha256': digest(args.compiler),
        'source_revision': subprocess.run(['git', '-C', str(root), 'rev-parse', 'HEAD'],
                                          capture_output=True, text=True).stdout.strip(),
        'source_dirty': bool(subprocess.run(['git', '-C', str(root), 'status', '--porcelain'],
                                            capture_output=True, text=True).stdout.strip()),
        'backend': str(args.backend),
        'backend_sha256': digest(args.backend),
        'backend_version': version([str(args.backend), '--help']),
        'backend_opt': args.backend_opt,
        'clang': version(clang + ['--version']),
        'clang_command': ' '.join(clang),
        'gcc': version(gcc + ['--version']),
        'gcc_command': ' '.join(gcc),
        'passes': PASSES,
        'notes': [
            'C++ is a structural translation of the same algorithm, not Nova source.',
            'NVC source->IR includes the delivery manifest when -o is used; the no-pass variant writes IR to stdout without a manifest.',
            'Clang -O2/-O0 source->LLVM IR is the closest counterpart to NVC source->IR; Clang/GCC object builds include their own code generators.',
            'NVC object builds add the Python manifest bridge and a separate LLVM 18 backend process.',
            'nvc_object_native uses the compiler driver object mode and invokes the LLVM 18 backend directly; no Python bridge or final link.',
            'Wall time includes process startup and file I/O; peak RSS and CPU time come from one GNU time run per variant.',
        ],
        'workloads': {},
    }

    for kind in selected:
        kind_record = {'sizes': list(sizes[kind]), 'cases': []}
        for size in sizes[kind]:
            case_dir = output / f'{kind}_{size}'
            case_dir.mkdir(parents=True, exist_ok=True)
            nova_path = case_dir / f'{kind}.nova'
            cpp_path = case_dir / f'{kind}.cpp'
            nova_path.write_text(nova_source(kind, size))
            cpp_path.write_text(cpp_source(kind, size))
            variants, ir_path, manifest_path = variants_for(
                case_dir, compiler, clang, gcc, args.bridge, args.backend, args.backend_opt,
                nova_path, cpp_path)
            case = {
                'kind': kind,
                'size': size,
                'nova_source_sha256': digest(nova_path),
                'cpp_source_sha256': digest(cpp_path),
                'nova_bytes': nova_path.stat().st_size,
                'cpp_bytes': cpp_path.stat().st_size,
                'variants': {},
            }
            print(f'== {kind} size={size}', flush=True)
            for name, (commands, products) in variants.items():
                calibration_start = time.perf_counter_ns()
                run_commands(commands, args.timeout)
                calibration_ms = (time.perf_counter_ns() - calibration_start) / 1e6
                warmup, samples = choose_samples(calibration_ms)
                # The calibration run already executed the command once and
                # serves as the first warmup.
                values = measure(commands, max(0, warmup - 1), samples, args.timeout)
                resource = peak_rss(commands, args.timeout)
                entry = {
                    'commands': [command_text(argv) + (f' > {path}' if path else '')
                                 for argv, path in commands],
                    'median_ms': statistics.median(values),
                    'min_ms': min(values),
                    'samples_ms': values,
                    'warmup': warmup,
                    'output_bytes': [Path(item).stat().st_size for item in products],
                }
                if products:
                    for product in products:
                        if str(product).endswith('.ll'):
                            stats = ir_stats(product)
                            if stats:
                                entry['ir'] = stats
                            break
                if resource:
                    entry.update(resource)
                case['variants'][name] = entry
                print(f'   {name:18s} {entry["median_ms"]:10.2f} ms'
                      + (f'  rss={resource["peak_rss_kb"]/1024:.1f} MiB' if resource else ''),
                      flush=True)
            try:
                case['profile'] = profile_case(args.profile_driver, kind, size, nova_path,
                                               case_dir, case['variants']['nvc_ir']['median_ms'],
                                               args.timeout)
            except subprocess.TimeoutExpired:
                case['profile'] = {'error': 'profile driver timed out'}
            kind_record['cases'].append(case)
        report['workloads'][kind] = kind_record

    destination = output / 'results.json'
    destination.write_text(json.dumps(report, ensure_ascii=False, indent=2) + '\n')
    print(f'Compile-time benchmark complete: {destination}')


if __name__ == '__main__':
    main()
