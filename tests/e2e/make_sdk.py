#!/usr/bin/env python3
"""Build the real Runtime interface and NVLD SDK for end-to-end tests.

This is a host/sysroot helper, not part of NVC: it uses the explicit GNU
files supplied by the user (`--sysroot`), the real `libnova_runtime.a` built by
NVC, NVLD's Runtime-interface generator and `nvld-sdk-bind`. No download or
implicit host search happens here.

Usage:
  python3 tests/e2e/make_sdk.py \
    --nvc-root /home/yys/nvc \
    --nvld-bin /home/yys/nvld/build/clang-release-local \
    --sysroot / --gcc-version 15 \
    --cxx /home/yys/.hermes/cache/scratch/clang-wsl \
    --nm /usr/lib/llvm-18/bin/llvm-nm \
    --output-dir build/nvld-e2e
"""
import argparse
import json
import pathlib
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--nvc-root', default='.')
    parser.add_argument('--nvld-bin', required=True)
    parser.add_argument('--sysroot', default='/')
    parser.add_argument('--gcc-version', default='15')
    parser.add_argument('--cxx', required=True)
    parser.add_argument('--nm', required=True)
    parser.add_argument('--archive', default='')
    parser.add_argument('--output-dir', default='build/nvld-e2e')
    args = parser.parse_args()
    nvc = pathlib.Path(args.nvc_root).resolve()
    nvld = pathlib.Path(args.nvld_bin).resolve()
    sysroot = pathlib.Path(args.sysroot).resolve()
    out = pathlib.Path(args.output_dir).resolve()
    out.mkdir(parents=True, exist_ok=True)
    runtime = pathlib.Path(args.archive) if args.archive else nvc / 'build/clang-release/runtime/libnova_runtime.a'
    runtime = runtime.resolve()
    if not runtime.is_file():
        raise SystemExit(f'missing Runtime archive: {runtime}')
    gcc = sysroot / 'usr/lib/gcc/x86_64-linux-gnu' / args.gcc_version
    libc = sysroot / 'usr/lib/x86_64-linux-gnu'
    required = [gcc / 'crtbeginT.o', gcc / 'crtend.o', gcc / 'libstdc++.a', gcc / 'libgcc.a',
                gcc / 'libgcc_eh.a', libc / 'crt1.o', libc / 'crti.o', libc / 'crtn.o',
                libc / 'libm.a', libc / 'libc.a']
    missing = [str(p) for p in required if not p.is_file()]
    if missing:
        raise SystemExit('missing fixed GNU SDK files: ' + ', '.join(missing))
    interface = out / 'runtime-interface.json'
    runtime_tool = nvld.parents[1] / 'tools/runtime-interface.py'
    if not runtime_tool.is_file():
        runtime_tool = nvld.parent / 'tools/runtime-interface.py'
    subprocess.run([sys.executable, str(runtime_tool),
                    '--include-root', str(nvc / 'include'), '--cxx', args.cxx,
                    '--nm', args.nm, '--archive', str(runtime), '--output', str(interface)],
                   check=True)
    target = {'profile': 'x86_64-linux-gnu', 'os': 'linux', 'arch': 'x86_64', 'environment': 'gnu',
              'cpu-features': [], 'minimum-os': '4.19', 'minimum-libc': '2.36',
              'abi': 'nvc-nova-2.0-elf-v1',
              'runtime': {'family': 'nova-runtime-v1', 'minimum-version': '1.0.0'}}
    before = [libc / 'crt1.o', libc / 'crti.o', gcc / 'crtbeginT.o']
    after = [gcc / 'crtend.o', libc / 'crtn.o']
    libraries = [runtime, gcc / 'libstdc++.a', libc / 'libm.a', gcc / 'libgcc.a',
                 gcc / 'libgcc_eh.a', libc / 'libc.a']
    provides = json.loads(interface.read_text(encoding='utf-8'))['provides']
    for entity in provides:
        entity['archive'] = '/' + str(runtime.relative_to(sysroot)) if runtime.is_relative_to(sysroot) else str(runtime)
    template = {
        'schema': 1, 'target': target, 'triple': 'x86_64-unknown-linux-gnu', 'runtime-version': '1.0.0',
        'crt-before': [{'path': '/' + str(p.relative_to(sysroot))} for p in before],
        'crt-after': [{'path': '/' + str(p.relative_to(sysroot))} for p in after],
        'libraries': [{'group': [{'path': '/' + str(p.relative_to(sysroot))} for p in libraries]}],
        'provides': provides,
        'linker-symbols': [{'name': prefix + section, 'section': section, 'boundary': boundary}
                           for section in ['__libc_IO_vtables', '__libc_atexit']
                           for prefix, boundary in [('__start_', 'start'), ('__stop_', 'end')]],
    }
    template_path = out / 'sdk-template.json'
    template_path.write_text(json.dumps(template, indent=2), encoding='utf-8')
    sdk = out / 'sdk.json'
    subprocess.run([str(nvld / 'nvld-sdk-bind'), str(template_path), str(sdk), str(sysroot)], check=True)
    print(json.dumps({'sdk': str(sdk), 'runtime-interface': str(interface), 'runtime': str(runtime)}))


if __name__ == '__main__':
    main()
