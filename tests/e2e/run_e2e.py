#!/usr/bin/env python3
"""Compile and execute generated Nova programs through NVC -> LLVM -> NVLD.

This is the end-to-end counterpart of tests/stress: each case must produce a
static ELF, run successfully, and match an independently computed exit status,
stdout and (for traps) stderr code. A sampled subset is also compiled with the
optimization pipeline.

Usage:
  python3 tests/e2e/generate_e2e.py --output build/e2e-corpus
  python3 tests/e2e/run_e2e.py \
    --corpus build/e2e-corpus \
    --nvc build/clang-release/nvc \
    --backend build/backend-llvm18/nova-llvm-backend \
    --nvld-bin /home/yys/nvld/build/clang-release-local \
    --sdk build/nvld-e2e/sdk.json \
    --runtime-interface build/nvld-e2e/runtime-interface.json \
    --jobs 6
"""
import argparse
import concurrent.futures
import json
import os
import pathlib
import shutil
import subprocess
import sys
import time

OPTIMIZED_PASSES = ['mem2reg', 'instcombine', 'simplifycfg', 'strip-dead-prototypes', 'globaldce', 'verify']


def run_case(args, case):
    started = time.perf_counter()
    work = pathlib.Path(args.workdir) / case['id']
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    sources = [str(pathlib.Path(args.corpus) / case['directory'] / name) for name in case['files'] if name.endswith('.nova')]
    result = {'id': case['id'], 'category': case['category'], 'status': 'ok',
              'plain': False, 'optimized': False, 'elapsed_ms': 0.0,
              'detail': '', 'stdout': '', 'stderr': '', 'command': ''}

    base = [args.nvc, '--emit=exe', '--target', 'x86_64-unknown-linux-gnu',
            '--package', 'e2e', '--abi-package-origin', 'local:e2e',
            '--abi-package-version', '1.0.0', '--backend', args.backend,
            '--nvld-object-bind', str(pathlib.Path(args.nvld_bin) / 'nvld-object-bind'),
            '--nvld-compiler-link', str(pathlib.Path(args.nvld_bin) / 'nvld-compiler-link'),
            '--sdk', args.sdk, '--runtime-interface', args.runtime_interface]

    def compile_and_run(label, passes):
        output = work / f'program-{label}'
        command = [*base, '-o', str(output)]
        for name in passes:
            command.extend(['--pass', name])
        command.extend(sources)
        result['command'] = ' '.join(command)
        try:
            built = subprocess.run(command, capture_output=True, text=True, timeout=args.timeout)
        except subprocess.TimeoutExpired:
            return 'timeout', 'compile/link timeout', ''
        if built.returncode != 0:
            return 'compile_error', f'exit={built.returncode}', built.stderr
        try:
            response = json.loads(built.stdout)
        except json.JSONDecodeError:
            return 'bad_linker_json', built.stdout[-500:], built.stderr
        if response.get('status') != 'ok':
            return 'linker_error', json.dumps(response)[-500:], built.stderr
        if not output.is_file() or output.read_bytes()[:4] != b'\x7fELF':
            return 'missing_elf', 'output is not an ELF file', built.stderr
        try:
            execution = subprocess.run([str(output)], input=case.get('stdin', ''), capture_output=True,
                                       text=True, timeout=args.timeout)
        except subprocess.TimeoutExpired:
            return 'run_timeout', 'execution timeout', ''
        if execution.returncode != case['expected_exit']:
            return 'exit_mismatch', f"expected {case['expected_exit']} got {execution.returncode}", execution.stderr
        if execution.stdout != case.get('expected_stdout', ''):
            return 'stdout_mismatch', f"expected {case.get('expected_stdout', '')!r} got {execution.stdout!r}", execution.stderr
        expected_stderr = case.get('expected_stderr_contains')
        if expected_stderr and expected_stderr not in execution.stderr:
            return 'stderr_mismatch', f"expected substring {expected_stderr!r}", execution.stderr
        return 'ok', '', execution.stderr

    try:
        status, detail, stderr = compile_and_run('plain', [])
        result['plain'] = status == 'ok'
        if status != 'ok':
            result['status'] = status
            result['detail'] = detail
            result['stderr'] = stderr[-4000:]
            return result
        # Run every third case through the optimizing pipeline as well.
        if int(case['id'].rsplit('_', 1)[1]) % args.optimize_every == 0:
            status, detail, stderr = compile_and_run('opt', OPTIMIZED_PASSES)
            result['optimized'] = status == 'ok'
            if status != 'ok':
                result['status'] = 'optimized_' + status
                result['detail'] = detail
                result['stderr'] = stderr[-4000:]
                return result
    finally:
        result['elapsed_ms'] = (time.perf_counter() - started) * 1000.0
        if result['status'] == 'ok' and not args.keep:
            shutil.rmtree(work, ignore_errors=True)
        elif result['status'] != 'ok':
            result['workdir'] = str(work)
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--corpus', default='build/e2e-corpus')
    parser.add_argument('--nvc', default='build/clang-release/nvc')
    parser.add_argument('--backend', default='build/backend-llvm18/nova-llvm-backend')
    parser.add_argument('--nvld-bin', required=True)
    parser.add_argument('--sdk', required=True)
    parser.add_argument('--runtime-interface', required=True)
    parser.add_argument('--workdir', default='build/e2e-work')
    parser.add_argument('--report', default='build/e2e-report')
    parser.add_argument('--jobs', type=int, default=min(6, os.cpu_count() or 1))
    parser.add_argument('--timeout', type=float, default=60.0)
    parser.add_argument('--optimize-every', type=int, default=3)
    parser.add_argument('--limit', type=int, default=0)
    parser.add_argument('--keep', action='store_true')
    args = parser.parse_args()
    manifest_path = pathlib.Path(args.corpus) / 'manifest.json'
    if not manifest_path.is_file():
        print(f'corpus manifest not found: {manifest_path}', file=sys.stderr)
        print('run tests/e2e/generate_e2e.py first', file=sys.stderr)
        return 2
    cases = json.loads(manifest_path.read_text(encoding='utf-8'))['cases']
    if args.limit:
        cases = cases[:args.limit]
    pathlib.Path(args.workdir).mkdir(parents=True, exist_ok=True)
    report = pathlib.Path(args.report)
    report.mkdir(parents=True, exist_ok=True)
    started = time.perf_counter()
    results = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        for future in concurrent.futures.as_completed([pool.submit(run_case, args, c) for c in cases]):
            results.append(future.result())
    elapsed = time.perf_counter() - started
    results.sort(key=lambda r: r['id'])
    failures = [r for r in results if r['status'] != 'ok']
    summary = {
        'cases': len(results), 'failures': len(failures), 'wall_seconds': round(elapsed, 3),
        'jobs': args.jobs, 'optimized_cases': sum(1 for r in results if r['optimized']),
        'by_category': {}, 'by_status': {}, 'failures_detail': failures,
        'max_elapsed_ms': max((r['elapsed_ms'] for r in results), default=0),
    }
    for r in results:
        summary['by_category'][r['category']] = summary['by_category'].get(r['category'], 0) + 1
        summary['by_status'][r['status']] = summary['by_status'].get(r['status'], 0) + 1
    (report / 'results.json').write_text(json.dumps(summary, indent=2, ensure_ascii=False), encoding='utf-8')
    lines = ['# Nova end-to-end NVLD test report', '',
             f'- Cases: **{summary["cases"]}**',
             f'- Failures: **{summary["failures"]}**',
             f'- Wall: {summary["wall_seconds"]:.1f} s with {summary["jobs"]} jobs',
             f'- Optimized additional compiles: {summary["optimized_cases"]}',
             f'- Slowest case: {summary["max_elapsed_ms"]:.1f} ms', '',
             '## Status', '']
    for key, count in sorted(summary['by_status'].items()):
        lines.append(f'- `{key}`: {count}')
    lines.extend(['', '## Categories', '', '| category | cases |', '|---|---:|'])
    for key, count in sorted(summary['by_category'].items()):
        lines.append(f'| {key} | {count} |')
    if failures:
        lines.extend(['', '## Failures', '', '| id | category | status | detail |', '|---|---|---|---|'])
        for r in failures:
            lines.append(f'| {r["id"]} | {r["category"]} | {r["status"]} | {r["detail"]} |')
    else:
        lines.extend(['', 'All generated programs linked and executed as expected.'])
    (report / 'summary.md').write_text('\n'.join(lines) + '\n', encoding='utf-8')
    print(f'cases={summary["cases"]} failures={summary["failures"]} wall={elapsed:.1f}s')
    print(f'report: {report / "summary.md"}')
    for r in failures[:20]:
        print(f'FAIL {r["id"]} [{r["status"]}] {r["detail"]}')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
