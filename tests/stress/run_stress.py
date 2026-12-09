#!/usr/bin/env python3
"""Run the generated Nova corpus through the real compiler under stress.

Checks, for every valid case:
  * nvc exits 0, emits non-empty IR and a manifest;
  * a sampled subset is compiled with --verify-each;
  * a sampled subset is compiled without Passes;
  * a sampled subset is compiled twice and the IR is byte-identical;
  * a sampled subset is handed to the real LLVM 18 backend bridge.

Invalid cases must be rejected without a signal; robustness cases may be
accepted or rejected, but must terminate without a signal or timeout.

Usage:
  python3 tests/stress/generate_corpus.py --output build/stress-corpus
  python3 tests/stress/run_stress.py \
    --corpus build/stress-corpus \
    --compiler build/clang-release/nvc \
    --backend build/backend-llvm18/nova-llvm-backend \
    --bridge tools/backend_bridge.py \
    --jobs 8
"""
import argparse
import concurrent.futures
import hashlib
import json
import os
import pathlib
import shutil
import subprocess
import sys
import time

PASSES = ['mem2reg', 'instcombine', 'simplifycfg', 'sccp', 'gvn', 'dce', 'verify']


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def command_for(args, case, output, manifest, extra=None):
    directory = pathlib.Path(args.corpus) / case['directory']
    sources = [str(directory / name) for name in case['files'] if name.endswith('.nova')]
    command = [args.compiler, '--target', 'x86_64-unknown-linux-gnu',
               '--manifest', str(manifest), '-o', str(output)]
    for name in PASSES:
        command.extend(['--pass', name])
    if extra:
        command.extend(extra)
    command.extend(sources)
    return command


def run_one(args, case):
    started = time.perf_counter()
    directory = pathlib.Path(args.corpus) / case['directory']
    work = pathlib.Path(args.workdir) / case['id']
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    result = {
        'id': case['id'], 'category': case['category'], 'kind': case['kind'],
        'elapsed_ms': 0.0, 'status': 'ok', 'detail': '', 'stderr': '',
        'object': False, 'verify_each': False, 'no_passes': False, 'deterministic': False,
    }
    stderr = ''

    def invoke(output, manifest, extra=None):
        command = command_for(args, case, output, manifest, extra)
        try:
            completed = subprocess.run(command, capture_output=True, text=True,
                                       timeout=args.timeout)
            return completed, ''
        except subprocess.TimeoutExpired:
            return None, 'timeout'
        except OSError as error:
            return None, f'launch-error: {error}'
        except Exception as error:  # keep the stress run alive on harness failures
            return None, f'harness-error: {error}'

    try:
        if case['kind'] == 'valid':
            output = work / 'out.ll'
            manifest = work / 'out.json'
            extra = ['--verify-each'] if (int(case['id'].rsplit('_', 1)[1]) % 10 == 0) else None
            completed, error = invoke(output, manifest, extra)
            if error:
                result['status'] = 'timeout' if error == 'timeout' else 'error'
                result['detail'] = error
            elif completed.returncode != 0:
                result['status'] = 'compile_error'
                result['detail'] = f'exit={completed.returncode}'
                stderr = completed.stderr
            elif not output.is_file() or output.stat().st_size == 0:
                result['status'] = 'empty_ir'
                result['detail'] = 'nvc did not emit IR'
                stderr = completed.stderr
            elif not manifest.is_file() or manifest.stat().st_size == 0:
                result['status'] = 'missing_manifest'
                result['detail'] = 'nvc did not emit manifest'
                stderr = completed.stderr
            else:
                result['verify_each'] = extra is not None
                # No-Pass endpoint on a sampled subset.
                if int(case['id'].rsplit('_', 1)[1]) % 20 == 0:
                    no_pass_output = work / 'no_pass.ll'
                    no_pass_manifest = work / 'no_pass.json'
                    command = [args.compiler, '--target', 'x86_64-unknown-linux-gnu',
                               '--manifest', str(no_pass_manifest), '-o', str(no_pass_output)]
                    command.extend(str(directory / name) for name in case['files'] if name.endswith('.nova'))
                    try:
                        no_pass = subprocess.run(command, capture_output=True, text=True,
                                                 timeout=args.timeout)
                        if no_pass.returncode != 0 or not no_pass_output.is_file():
                            result['status'] = 'no_pass_error'
                            result['detail'] = f'exit={no_pass.returncode}'
                            stderr = no_pass.stderr
                        else:
                            result['no_passes'] = True
                    except subprocess.TimeoutExpired:
                        result['status'] = 'no_pass_timeout'
                        result['detail'] = 'timeout'
                # Determinism on a sampled subset.
                if result['status'] == 'ok' and int(case['id'].rsplit('_', 1)[1]) % 20 == 0:
                    repeat = work / 'repeat.ll'
                    repeat_manifest = work / 'repeat.json'
                    command = command_for(args, case, repeat, repeat_manifest)
                    try:
                        again = subprocess.run(command, capture_output=True, text=True,
                                               timeout=args.timeout)
                        if again.returncode != 0 or not repeat.is_file():
                            result['status'] = 'repeat_error'
                            result['detail'] = f'exit={again.returncode}'
                        elif sha256(output) != sha256(repeat):
                            result['status'] = 'nondeterministic_ir'
                            result['detail'] = 'two identical runs produced different IR'
                        else:
                            result['deterministic'] = True
                    except subprocess.TimeoutExpired:
                        result['status'] = 'repeat_timeout'
                        result['detail'] = 'timeout'
                # Object delivery on a sampled subset.
                if result['status'] == 'ok' and args.backend and int(case['id'].rsplit('_', 1)[1]) % 25 == 0:
                    obj = work / 'out.o'
                    bridge = [sys.executable, args.bridge, '--backend', args.backend,
                              '--input', str(output), '--manifest', str(manifest),
                              '--output', str(obj), '--opt', '0']
                    try:
                        built = subprocess.run(bridge, capture_output=True, text=True,
                                               timeout=args.timeout)
                        if built.returncode != 0 or not obj.is_file() or obj.stat().st_size == 0:
                            result['status'] = 'backend_error'
                            result['detail'] = f'exit={built.returncode}'
                            stderr = built.stderr
                        else:
                            result['object'] = True
                    except subprocess.TimeoutExpired:
                        result['status'] = 'backend_timeout'
                        result['detail'] = 'timeout'
        else:
            output = work / 'out.ll'
            manifest = work / 'out.json'
            completed, error = invoke(output, manifest)
            if error:
                result['status'] = 'timeout' if error == 'timeout' else 'error'
                result['detail'] = error
            elif completed.returncode < 0:
                result['status'] = 'signal'
                result['detail'] = f'signal {-completed.returncode}'
                stderr = completed.stderr
            elif case['kind'] == 'invalid' and completed.returncode == 0:
                # A source labelled invalid was accepted; this is a real finding,
                # not a harness failure, so surface it in the report.
                result['status'] = 'unexpected_accept'
                result['detail'] = 'invalid case compiled successfully'
                stderr = completed.stderr
            elif case['kind'] == 'invalid' and ('error' not in completed.stderr.lower()):
                result['status'] = 'silent_rejection'
                result['detail'] = f'exit={completed.returncode}, no diagnostic text'
                stderr = completed.stderr
            else:
                result['status'] = 'ok'
                result['detail'] = f'exit={completed.returncode}'
    finally:
        result['elapsed_ms'] = (time.perf_counter() - started) * 1000.0
        result['stderr'] = stderr[-4000:]
        if result['status'] == 'ok' and not args.keep:
            shutil.rmtree(work, ignore_errors=True)
        elif result['status'] != 'ok':
            result['workdir'] = str(work)
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--corpus', default='build/stress-corpus')
    parser.add_argument('--compiler', default='build/clang-release/nvc')
    parser.add_argument('--backend', default='build/backend-llvm18/nova-llvm-backend')
    parser.add_argument('--bridge', default='tools/backend_bridge.py')
    parser.add_argument('--workdir', default='build/stress-work')
    parser.add_argument('--report', default='build/stress-report')
    parser.add_argument('--jobs', type=int, default=min(8, os.cpu_count() or 1))
    parser.add_argument('--timeout', type=float, default=5.0)
    parser.add_argument('--limit', type=int, default=0, help='debug: run only the first N cases')
    parser.add_argument('--keep', action='store_true')
    args = parser.parse_args()
    manifest_path = pathlib.Path(args.corpus) / 'manifest.json'
    if not manifest_path.is_file():
        print(f'corpus manifest not found: {manifest_path}', file=sys.stderr)
        print('run tests/stress/generate_corpus.py first', file=sys.stderr)
        return 2
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    cases = manifest['cases'][:args.limit] if args.limit else manifest['cases']
    pathlib.Path(args.workdir).mkdir(parents=True, exist_ok=True)
    pathlib.Path(args.report).mkdir(parents=True, exist_ok=True)
    started = time.perf_counter()
    results = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        futures = [pool.submit(run_one, args, case) for case in cases]
        for future in concurrent.futures.as_completed(futures):
            results.append(future.result())
    elapsed = time.perf_counter() - started
    results.sort(key=lambda r: r['id'])
    failures = [r for r in results if r['status'] != 'ok']
    summary = {
        'cases': len(results), 'failures': len(failures), 'wall_seconds': round(elapsed, 3),
        'jobs': args.jobs, 'timeout_seconds': args.timeout,
        'by_kind': {}, 'by_category': {}, 'by_status': {},
        'object_samples': sum(1 for r in results if r['object']),
        'verify_each_samples': sum(1 for r in results if r['verify_each']),
        'no_pass_samples': sum(1 for r in results if r['no_passes']),
        'deterministic_samples': sum(1 for r in results if r['deterministic']),
        'failures_detail': failures,
        'max_elapsed_ms': max((r['elapsed_ms'] for r in results), default=0),
    }
    for r in results:
        summary['by_kind'][r['kind']] = summary['by_kind'].get(r['kind'], 0) + 1
        summary['by_category'][r['category']] = summary['by_category'].get(r['category'], 0) + 1
        summary['by_status'][r['status']] = summary['by_status'].get(r['status'], 0) + 1
    report = pathlib.Path(args.report)
    (report / 'results.json').write_text(json.dumps(summary, indent=2, ensure_ascii=False), encoding='utf-8')
    lines = ['# Nova compiler stress report', '',
             f'- Cases: **{summary["cases"]}**',
             f'- Failures: **{summary["failures"]}**',
             f'- Wall: {summary["wall_seconds"]:.1f} s with {summary["jobs"]} jobs',
             f'- Object samples: {summary["object_samples"]}, verify-each samples: {summary["verify_each_samples"]}, '
             f'no-Pass samples: {summary["no_pass_samples"]}, deterministic samples: {summary["deterministic_samples"]}',
             f'- Slowest case: {summary["max_elapsed_ms"]:.1f} ms', '',
             '## Status', '']
    for key, count in sorted(summary['by_status'].items()):
        lines.append(f'- `{key}`: {count}')
    lines.extend(['', '## Categories', '', '| category | cases |', '|---|---:|'])
    for key, count in sorted(summary['by_category'].items()):
        lines.append(f'| {key} | {count} |')
    if failures:
        lines.extend(['', '## Failures', '', '| id | category | status | detail | stderr |', '|---|---|---|---|---|'])
        for r in failures:
            err = r['stderr'].replace('\n', ' ').replace('|', '\\|')[:300]
            lines.append(f'| {r["id"]} | {r["category"]} | {r["status"]} | {r["detail"]} | {err} |')
    else:
        lines.extend(['', 'No failures.'])
    (report / 'summary.md').write_text('\n'.join(lines) + '\n', encoding='utf-8')
    print(f'cases={summary["cases"]} failures={summary["failures"]} wall={elapsed:.1f}s')
    print(f'report: {report / "summary.md"}')
    for r in failures[:20]:
        print(f'FAIL {r["id"]} [{r["status"]}] {r["detail"]} {r["stderr"].splitlines()[:1]}')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
