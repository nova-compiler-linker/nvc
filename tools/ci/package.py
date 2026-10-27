#!/usr/bin/env python3
"""Package the LLVM-independent native driver; test the extracted distribution."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import tarfile
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[2]


def run(command):
    return subprocess.run([str(x) for x in command], check=True, text=True,
                          capture_output=True, timeout=60).stdout


def smoke(directory):
    suffix = '.exe' if os.name == 'nt' else ''
    compiler = directory / 'bin' / ('nvc' + suffix)
    run([compiler, '--help'])
    run([directory / 'bin' / ('nvc-frontend' + suffix), '--help'])
    with tempfile.TemporaryDirectory(prefix='nvc release smoke ') as tmp:
        tmp = Path(tmp)
        output = tmp / 'smoke.ll'
        manifest = tmp / 'smoke.json'
        run([compiler, '--target', 'x86_64-unknown-linux-gnu', '--entrypoint',
             '--manifest', manifest, '-o', output, directory / 'examples' / 'smoke.nova'])
        data = json.loads(manifest.read_text(encoding='utf-8'))
        ir = output.read_bytes()
        fingerprint = 14695981039346656037
        for byte in ir:
            fingerprint = ((fingerprint ^ byte) * 1099511628211) & ((1 << 64) - 1)
        if (data.get('target') != 'x86_64-unknown-linux-gnu' or
                data.get('runtime_abi') != 'nova-runtime-v1' or
                data.get('ir_fingerprint_fnv1a64') != f'{fingerprint:016x}' or
                b'define i32 @"main"(' not in ir):
            raise RuntimeError('packaged compiler produced an invalid delivery artifact')
        # Piped stdout must carry identical bytes, including on Windows.
        piped = subprocess.run([str(compiler), '--target', 'x86_64-unknown-linux-gnu',
                                '--entrypoint', '--manifest', str(tmp / 'stdout.json'),
                                str(directory / 'examples' / 'smoke.nova')],
                               check=True, capture_output=True, timeout=60)
        if piped.stdout != ir:
            raise RuntimeError('stdout changed the manifest-fingerprinted IR bytes')
        invalid = tmp / 'invalid.nova'
        invalid.write_text('function main() -> int { return true; }', encoding='utf-8')
        rejected = subprocess.run([str(compiler), '--target', 'x86_64-unknown-linux-gnu',
                                   '-o', str(tmp / 'invalid.ll'), str(invalid)],
                                  capture_output=True, timeout=60)
        if rejected.returncode == 0 or (tmp / 'invalid.ll').exists():
            raise RuntimeError('packaged compiler accepted an invalid source')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--platform', choices=['ubuntu-24.04-x86_64', 'macos-arm64', 'windows-x86_64'], required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    expected = 'arm64' if args.platform == 'macos-arm64' else 'x86_64'
    actual = platform.machine().lower().replace('amd64', 'x86_64').replace('aarch64', 'arm64')
    if actual != expected:
        raise RuntimeError(f'package architecture mismatch: {actual} != {expected}')
    revision = run(['git', '-C', ROOT, 'rev-parse', 'HEAD']).strip()
    version = (os.environ['GITHUB_REF_NAME'] if os.environ.get('GITHUB_REF_TYPE') == 'tag'
               else 'dev-' + revision[:12])
    if not re.fullmatch(r'[a-zA-Z0-9.-]+', version):
        raise RuntimeError('unsafe version string')
    name = f'nvc-{version}-{args.platform}'
    args.output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='nvc-package-') as staging:
        directory = Path(staging) / name
        (directory / 'bin').mkdir(parents=True)
        (directory / 'examples').mkdir()
        suffix = '.exe' if os.name == 'nt' else ''
        binary_dir = args.build / 'Release' if os.name == 'nt' else args.build
        for binary in ['nvc', 'nvc-frontend']:
            shutil.copy2(binary_dir / (binary + suffix), directory / 'bin' / (binary + suffix))
        for file in ['LICENSE', 'NOTICE']:
            shutil.copy2(ROOT / file, directory / file)
        shutil.copy2(ROOT / 'docs' / 'releases.md', directory / 'README.md')
        shutil.copytree(ROOT / 'diagnostics' / 'locales', directory / 'share' / 'nvc' / 'locales')
        shutil.copy2(ROOT / 'tools' / 'backend_bridge.py', directory / 'bin' / 'backend_bridge.py')
        (directory / 'examples' / 'smoke.nova').write_text(
            'function main() -> int { let sum=0; for i in range(10) { sum=sum+i; } return sum; }\n', encoding='utf-8')
        (directory / 'build-info.json').write_text(json.dumps({
            'version': version, 'source_revision': revision, 'platform': args.platform,
            'target': 'x86_64-unknown-linux-gnu', 'configuration': 'Release',
            'contains_llvm_backend': False, 'contains_production_runtime': False,
            'binaries_sha256': {p.name: hashlib.sha256(p.read_bytes()).hexdigest()
                                for p in (directory / 'bin').iterdir()},
        }, indent=2) + '\n', encoding='utf-8')
        if os.name == 'nt':
            archive = args.output / (name + '.zip')
            with zipfile.ZipFile(archive, 'w', compression=zipfile.ZIP_DEFLATED) as stream:
                for path in sorted(directory.rglob('*')):
                    if path.is_file():
                        stream.write(path, path.relative_to(directory.parent))
        else:
            archive = args.output / (name + '.tar.gz')
            with tarfile.open(archive, 'w:gz') as stream:
                stream.add(directory, arcname=name)
        # Verify what users download, outside the build tree, before upload.
        extracted = Path(staging) / 'extracted package'
        shutil.unpack_archive(archive, extracted)
        smoke(extracted / name)
        checksum = hashlib.sha256(archive.read_bytes()).hexdigest()
        Path(str(archive) + '.sha256').write_text(f'{checksum}  {archive.name}\n', encoding='utf-8')
        print(f'Extracted package passed source/manifest/rejection checks: {archive}')


if __name__ == '__main__':
    main()
