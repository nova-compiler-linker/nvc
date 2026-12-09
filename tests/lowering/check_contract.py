#!/usr/bin/env python3
"""Check the single AST schema and the file-based backend bridge contract."""
import argparse
import json
import os
import pathlib
import subprocess
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--demo', required=True)
    args = parser.parse_args()
    root = pathlib.Path(__file__).resolve().parents[2]
    contract = (root/'docs/middle-end/Nova-AST交接契约-单文件版.md').read_text(encoding='utf-8')
    schema = contract.split('<!-- AST_SCHEMA_BEGIN -->')[1].split('```cpp\n')[1].split('```')[0]
    header = (root/'include/nvc/lowering/TypedAST.h').read_text(encoding='utf-8')
    assert schema[schema.index('#pragma once'):].strip() == header[header.index('#pragma once'):].strip(), 'AST schema drift'
    with tempfile.TemporaryDirectory(prefix='nvc contract ') as temporary:
        directory = pathlib.Path(temporary)
        manifest = directory/'module.json'
        ir = directory/'module.ll'
        demo = subprocess.run([args.demo, '--manifest', str(manifest)], capture_output=True, check=True)
        ir.write_bytes(demo.stdout)
        data = json.loads(manifest.read_text(encoding='utf-8'))
        assert data['runtime_abi'] == 'nova-runtime-v1' and data['exports']
        backend = directory/'fake-backend.py'
        backend.write_text('#!'+sys.executable+'\nimport pathlib,sys\nargs=sys.argv[1:]\nassert args[-1]=="x86_64-unknown-linux-gnu"\nexpected=args[args.index("--fingerprint")+1]\ndata=pathlib.Path(args[args.index("-i")+1]).read_bytes()\nh=14695981039346656037\nfor byte in data:\n h=((h^byte)*1099511628211)&((1<<64)-1)\nif f"{h:016x}"!=expected: sys.exit(2)\npathlib.Path(args[args.index("-o")+1]).write_text("accepted")\n')
        backend.chmod(0o700)
        if os.name == 'nt':
            launcher = directory/'fake-backend.cmd'
            launcher.write_text('@echo off\n"'+sys.executable+'" "'+str(backend)+'" %*\n', encoding='utf-8')
            backend = launcher
        output = directory/'output.o'
        command = [sys.executable, str(root/'tools/backend_bridge.py'), '--backend', str(backend), '--input', str(ir), '--manifest', str(manifest), '--output', str(output)]
        subprocess.run(command, check=True)
        assert output.read_text(encoding='utf-8') == 'accepted'
        output.unlink()
        ir.write_bytes(demo.stdout+b'\n; changed\n')
        rejected = subprocess.run(command, capture_output=True)
        assert rejected.returncode == 2 and not output.exists(), 'mismatched manifest was accepted'
        ir.write_bytes(demo.stdout)
        data['target'] = 'aarch64-unknown-linux-gnu'
        manifest.write_text(json.dumps(data))
        rejected = subprocess.run(command, capture_output=True)
        assert rejected.returncode == 2 and not output.exists(), 'wrong target was accepted'
    print('AST schema and backend bridge contracts passed')


if __name__ == '__main__':
    main()
