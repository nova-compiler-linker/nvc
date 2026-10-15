#!/usr/bin/env python3
"""Invoke the separately built backend without linking LLVM into the middle-end."""
import argparse
import json
import pathlib
import subprocess
import sys


def main():
    parser=argparse.ArgumentParser()
    parser.add_argument('--backend',required=True,help='built nova-llvm-backend executable (LLVM 18)')
    parser.add_argument('--input',required=True,help='lowered .ll file')
    parser.add_argument('--manifest',required=True,help='matching lowering manifest JSON')
    parser.add_argument('--output',required=True)
    parser.add_argument('--emit',choices=['obj','asm'],default='obj')
    parser.add_argument('--opt',choices=['0','1','2','3'],default='0')
    args=parser.parse_args()
    manifest=json.loads(pathlib.Path(args.manifest).read_text(encoding='utf-8'))
    if(manifest.get('schema')!=1 or manifest.get('llvm_ir_version')!=18 or manifest.get('runtime_abi')!='nova-runtime-v1' or manifest.get('target')!='x86_64-unknown-linux-gnu'):
        raise ValueError('manifest is not a supported LLVM-18 / nova-runtime-v1 backend delivery')
    # argv is passed directly; paths and symbols are never interpolated into shell code.
    command=[args.backend,'-i',args.input,'-o',args.output,'--emit',args.emit,'--opt',args.opt,'--target',manifest['target']]
    return subprocess.run(command,check=False).returncode


if __name__=='__main__':
    try:
        sys.exit(main())
    except (OSError,ValueError,KeyError) as error:
        print(f'backend bridge: {error}',file=sys.stderr)
        sys.exit(2)
