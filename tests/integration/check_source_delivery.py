#!/usr/bin/env python3
"""Real Nova source acceptance. Uses the explicitly test-only RuntimeFixture."""
import argparse
import json
import pathlib
import struct
import subprocess
import sys
import tempfile

CASES = {
    'basic': ('function main() -> int { return 42; }', 42),
    'range': ('function main() -> int { let s=0; for i in range(10) { s=s+i; } return s; }', 45),
    'range_two': ('function main() -> int { let s=0; for i in range(3,6) { s=s+i; } return s; }', 12),
    'range_negative': ('function main() -> int { let s=0; for i in range(5,0,-2) { s=s+i; } return s; }', 9),
    'range_order': ('function next(x:&int) -> int { let v=x; x=x+1; return v; } function main() -> int { let x=0; let s=0; for i in range(next(x),next(x),next(x)) { s=s+i; } return x*10+s; }', 30),
    'loop_exit': ('function main() -> int { let s=0; for i in range(10) { if i==2 { continue; } if i==5 { break; } s=s+i; } return s; }', 8),
    'snapshot': ('function main() -> int { let a=1; let b=2; a,b=b,a; return a*10+b; }', 21),
    'short_circuit': ('function change(x: &int) -> bool { x=99; return true; } function main() -> int { let x=42; let a=false and change(x); let b=true or change(x); return x; }', 42),
    'reference': ('function bump(x: &int) -> void { x=x+1; } function main() -> int { let x=41; bump(x); return x; }', 42),
    'array': ('function swap(a: &array[int | 3]) -> void { a[0],a[2]=a[2],a[0]; } function main() -> int { let a: array[int | 3]=[1,2,3]; swap(a); return a[0]*10+a[2]; }', 31),
    'object': ('class box { public { value:int; function __constructor__(x:int) { value=x; } function get() -> int { return value; } } } function main() -> int { let b=box(42); return b.get(); }', 42),
    'virtual': ('class base { public { function value() -> int { return 1; } } } class child <- public base { public { override function value() -> int { return 42; } } } function main() -> int { let b:base=child(); return b.value(); }', 42),
    'super': ('class base { public { n:int; function __constructor__(x:int) { n=x; } function value() -> int { return n; } } } class child <- public base { public { function __constructor__() { super.__constructor__(40); } override function value() -> int { return super.value()+2; } } } function main() -> int { let b=child(); return b.value(); }', 42),
    'utf8_slice': ('function main() -> int { let s="hé"; let v=s[1:3]; return int(v[0]); }', 195),
    'string_content': ('function main() -> int { let a="abc"; let b="zabc"; let v=b[1:4]; if a==v { return 42; } return 1; }', 42),
    'async': ('async function twice(n:int) -> int { return n*2; } async function main() -> int { let t=twice(21); return await t; }', 42),
    'generator_await': ('async function twice(x:int) -> int { return x*2; } async function count() -> int { let t=twice(21); yield await t; } async function main() -> int { let s=count(); let n=0; for x in s { n=n+x; } return n; }', 42),
    'wait_on_break': ('async function add(x:&int) -> void { x=x+1; } async function main() -> int { let n=0; for i in range(3) { let t=add(n); break; } return n; }', 1),
    'wait_on_continue': ('async function add(x:&int) -> void { x=x+1; } async function main() -> int { let n=0; for i in range(3) { let t=add(n); continue; } return n; }', 3),
    'generator': ('async function count(n:int) -> int { for i in range(n) { yield i; } } async function main() -> int { let s=count(4); let sum=0; for x in s { sum=sum+x; } return sum; }', 6),
    'wait_on_return': ('async function set(x:&int) -> void { x=42; } async function worker(x:&int) -> void { let t=set(x); return; } async function main() -> int { let x=0; let t=worker(x); await t; return x; }', 42),
    'overflow': ('function add(x:int) -> int { return x+1; } function main() -> int { return add(2147483647); }', 134),
    'divide_zero': ('function divide(x:int) -> int { return 1/x; } function main() -> int { return divide(0); }', 134),
    'bounds': ('function at(a:const &array[int | 2], i:int) -> int { return a[i]; } function main() -> int { let a:array[int | 2]=[1,2]; return at(a,2); }', 134),
}
PASSES = ['mem2reg', 'instcombine', 'simplifycfg', 'sccp', 'gvn', 'dce', 'verify']


def run(args):
    return subprocess.run([str(a) for a in args], capture_output=True, text=True, timeout=45)


def require(args):
    p = run(args)
    if p.returncode:
        raise RuntimeError(f'{args[0]} failed ({p.returncode}): {p.stdout}\n{p.stderr}')
    return p


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--compiler', required=True)
    parser.add_argument('--clang', required=True)
    parser.add_argument('--llvm-as', required=True)
    parser.add_argument('--backend')
    args = parser.parse_args()
    root = pathlib.Path(__file__).resolve().parents[2]
    host = require([args.clang, '-dumpmachine']).stdout.strip()
    with tempfile.TemporaryDirectory(prefix='nvc-source-') as temp:
        temp = pathlib.Path(temp)
        runtime = temp/'runtime.o'
        require([args.clang, '-std=c++17', '-I', root/'include', '-c', root/'tests/lowering/RuntimeFixture.cpp', '-o', runtime])
        for name, (code, expected) in CASES.items():
            source = temp/(name+'.nova'); source.write_text(code, encoding='utf-8')
            for optimized in [False, True]:
                ir = temp/(name+('.opt.ll' if optimized else '.ll'))
                command = [args.compiler, '--target', 'x86_64-unknown-linux-gnu', '--entrypoint', '-o', ir, source]
                if optimized:
                    for p in PASSES: command += ['--pass', p]
                require(command)
                manifest = pathlib.Path(str(ir)+'.json')
                data = json.loads(manifest.read_text())
                assert data['target']=='x86_64-unknown-linux-gnu' and data['runtime_abi']=='nova-runtime-v1'
                assert any(e['symbol']=='main' for e in data['exports'])
                require([args.llvm_as, ir, '-o', temp/'verified.bc'])
                obj = temp/'delivery.o'
                if args.backend:
                    assembly = pathlib.Path(str(ir)+'.s')
                    require([sys.executable, root/'tools/backend_bridge.py', '--backend', args.backend, '--input', ir, '--manifest', manifest, '--output', assembly, '--emit', 'asm'])
                    require([args.clang, '-target', 'x86_64-unknown-linux-gnu', '-c', assembly, '-o', obj])
                else:
                    require([args.clang, '-target', 'x86_64-unknown-linux-gnu', '-c', ir, '-o', obj])
                header = obj.read_bytes()[:20]
                assert header[:5]==b'\x7fELF\x02' and struct.unpack_from('<H',header,18)[0]==62
                local = temp/'host.ll'
                local.write_text(ir.read_text().replace('target triple = "x86_64-unknown-linux-gnu"',f'target triple = "{host}"'))
                actual_backend = args.backend and host.startswith('x86_64-') and 'linux' in host
                code_file = obj if actual_backend else local
                flags = ['-no-pie'] if actual_backend else []
                require([args.clang, *flags, code_file, runtime, '-o', temp/'program'])
                result = run([temp/'program'])
                assert result.returncode==expected, (name,optimized,expected,result.returncode,result.stderr)
                if expected==134:
                    assert 'NOVA-R-' in result.stderr and str(source) in result.stderr, (name,result.stderr)
            print(f'{name}: source -> IR -> object -> execution passed before/after optimization',flush=True)
        # Caller-selected module set; resolve references without modifying either AST.
        helper=temp/'helper.nova';helper.write_text('function answer() -> int { return 42; }')
        main=temp/'main.nova';main.write_text('function main() -> int { return helper::answer(); }')
        ir=temp/'modules.ll'
        require([args.compiler,'--target','x86_64-unknown-linux-gnu','--entrypoint','-o',ir,main,helper])
        local=temp/'host.ll';local.write_text(ir.read_text().replace('target triple = "x86_64-unknown-linux-gnu"',f'target triple = "{host}"'))
        require([args.clang,local,runtime,'-o',temp/'program'])
        assert run([temp/'program']).returncode==42
        # Rejections must not publish a successful artifact or overwrite input.
        invalid=temp/'invalid.nova';invalid.write_text('function main() -> int { return true; }')
        absent=temp/'rejected.ll'
        result=run([args.compiler,'--target','x86_64-unknown-linux-gnu','-o',absent,invalid])
        assert result.returncode==1 and 'NOVA-E-' in result.stderr and not absent.exists() and not pathlib.Path(str(absent)+'.json').exists()
        original=main.read_bytes()
        assert run([args.compiler,'--target','x86_64-unknown-linux-gnu','-o',main,main]).returncode==2 and main.read_bytes()==original
        assert run([args.compiler,main]).returncode==2
        print(f'{len(CASES)} programs validated before/after optimization; multi-module and rejection checks passed.')
        print('RuntimeFixture is a test substitute. '+('Actual LLVM-18 backend assembly generated and assembled to x86-64 ELF.' if args.backend else 'Installed Clang used; actual LLVM-18 backend not exercised.'))


if __name__=='__main__': main()
