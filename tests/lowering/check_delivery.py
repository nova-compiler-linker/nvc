#!/usr/bin/env python3
"""External-tool acceptance of emitted IR; not a compiler runtime dependency."""
import argparse
import pathlib
import json
import sys
import struct
import subprocess
import tempfile


def run(argv, **kwargs):
    return subprocess.run(argv, capture_output=True, text=True, timeout=30, **kwargs)


def require(process, message):
    if process.returncode:
        raise RuntimeError(f"{message}: exit {process.returncode}\n{process.stdout}\n{process.stderr}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--generator', required=True)
    parser.add_argument('--clang', required=True)
    parser.add_argument('--llvm-as', required=True)
    parser.add_argument('--backend', help='optional built LLVM-18 backend executable')
    args = parser.parse_args()
    source = pathlib.Path(__file__).resolve().parent
    with tempfile.TemporaryDirectory(prefix='nvc-lowering-') as directory:
        directory = pathlib.Path(directory)
        require(run([args.generator, str(directory)]), 'generate lowering cases')
        host = run([args.clang, '-dumpmachine'])
        require(host, 'host compiler target')
        runtime = directory/'runtime.o'
        require(run([args.clang, '-std=c++17', '-I', str(source.parent.parent/'include'), '-c', str(source/'RuntimeFixture.cpp'), '-o', str(runtime)]), 'compile test protocol fixture')
        cases = {
            'borrow_join': ('int entry(bool);', 'return entry(true)==42 && entry(false)==24?0:1;'),
            'input_outputs': ('int entry();', 'return entry()==84?0:1;'),
            'format_output': ('int entry();', 'return entry()==2?0:1;'),
            'borrowed_generator': ('void* entry(); int nvc_test_run(void*);', 'return nvc_test_run(entry())==42?0:1;'),
            'task_break_wait': ('void* entry(); int nvc_test_run(void*);', 'return nvc_test_run(entry())==1?0:1;'),
            'task_continue_wait': ('void* entry(); int nvc_test_run(void*);', 'return nvc_test_run(entry())==3?0:1;'),
            'generator_children': ('void* entry(); int nvc_test_run(void*);', 'return nvc_test_run(entry())==1?0:1;'),
            'native_char': ('int entry(); unsigned char nvc_test_echo(unsigned char c){return c;}', 'return entry()==255?0:1;'),
            'reference_call': ('int entry();', 'return entry()==42?0:1;'),
            'returned_reference': ('int entry();', 'return entry()==42?0:1;'),
            'temporary_reference': ('int entry();', 'return entry()==42?0:1;'),
            'string_slice': ('int entry();', 'return entry()==169?0:1;'),
            'global_strings': ('int entry();', 'return entry()==169?0:1;'),
            'global_float': ('int entry();', 'return entry()==42?0:1;'),
            'array_each': ('int entry();', 'return entry()==42?0:1;'),
            'task_block_wait': ('void* entry(); int nvc_test_run(void*);', 'return nvc_test_run(entry())==1?0:1;'),
            'repeated_await': ('void* entry(); int nvc_test_run(void*);', 'return nvc_test_run(entry())==42?0:1;'),
            'short_circuit': ('int entry(int);', 'return entry(0)==42?0:1;'),
            'checked_add': ('int entry(int,int);', 'if(argc>1)return entry(2147483647,1); return entry(20,22)==42?0:1;'),
            'checked_div': ('int entry(int,int);', 'if(argc>1)return entry(-2147483647-1,argv[1][0]==\'z\'?0:-1); return entry(84,2)==42?0:1;'),
            'float_to_int': ('int entry(double);', 'if(argc>1)return entry(argv[1][0]==\'n\'?std::numeric_limits<double>::quiet_NaN():2147483648.0); return entry(42.9)==42 && entry(-2147483648.75)==(-2147483647-1)?0:1;'),
            'utf8_index': ('int entry();', 'return entry()==169?0:1;'),
            'string_equal': ('bool entry();', 'return entry()?0:1;'),
            'swap': ('int entry();', 'return entry()==22?0:1;'),
            'array_index': ('int entry();', 'return entry()==42?0:1;'),
            'virtual_call': ('int entry();', 'return entry()==42?0:1;'),
            'range': ('int entry();', 'return entry()==45?0:1;'),
            'async_await': ('void* entry(); int nvc_test_run(void*);', 'return nvc_test_run(entry())==42?0:1;'),
            'async_range': ('void* entry(); int nvc_test_run(void*);', 'return nvc_test_run(entry())==3?0:1;'),
            'generator': ('void* entry(); int nvc_test_run(void*);', 'return nvc_test_run(entry())==42?0:1;'),
            'generator_abandon': ('void* entry(); int nvc_test_run(void*);', 'return nvc_test_run(entry())==7?0:1;'),
        }
        checked = 0
        for ir in sorted(directory.glob('*.ll')):
            manifest = json.loads(ir.with_suffix('.json').read_text())
            assert manifest['target'] == 'x86_64-unknown-linux-gnu' and manifest['runtime_abi'] == 'nova-runtime-v1'
            assert 'imports' in manifest and 'exports' in manifest
            fingerprint = 14695981039346656037
            for byte in ir.read_bytes():
                fingerprint = ((fingerprint ^ byte) * 1099511628211) & ((1 << 64) - 1)
            assert manifest['ir_fingerprint_fnv1a64'] == f'{fingerprint:016x}'
            require(run([args.llvm_as, str(ir), '-o', str(directory/'verify.bc')]), f'verify {ir.name}')
            obj = directory/'target.o'
            if args.backend:
                require(run([sys.executable, str(source.parent.parent/'tools/backend_bridge.py'), '--backend', args.backend, '--input', str(ir), '--manifest', str(ir.with_suffix('.json')), '--output', str(obj)]), f'backend bridge {ir.name}')
            else:
                require(run([args.clang, '-target', 'x86_64-unknown-linux-gnu', '-c', str(ir), '-o', str(obj)]), f'cross-codegen {ir.name}')
            header = obj.read_bytes()[:20]
            assert header[:5] == b'\x7fELF\x02' and struct.unpack_from('<H', header, 18)[0] == 62, ir.name
            # Execution uses a separate host-target copy. The delivery artifact
            # remains x86-64 Linux; a macOS/arm64 host is never its ABI source.
            local_ir = directory/'host.ll'
            local_ir.write_text(ir.read_text().replace('target triple = "x86_64-unknown-linux-gnu"', f'target triple = "{host.stdout.strip()}"'))
            name = ir.name.split('.')[0]
            if name not in cases:
                continue
            declaration, body = cases[name]
            harness = directory/'harness.cpp'
            harness.write_text('#include <limits>\nextern "C" {'+declaration+'}\nint main(int argc,char**argv){'+body+'}\n')
            executable = directory/'program'
            use_backend_object = bool(args.backend) and host.stdout.startswith('x86_64-') and 'linux' in host.stdout
            code = obj if use_backend_object else local_ir
            flags = ['-no-pie'] if use_backend_object else []
            require(run([args.clang, '-std=c++17', *flags, str(code), str(harness), str(runtime), '-o', str(executable)]), f'host build {ir.name}')
            require(run([str(executable)]), f'execute {ir.name}')
            failures = {'checked_add': ['overflow'], 'checked_div': ['zero', 'overflow'], 'float_to_int': ['nan', 'overflow']}.get(name, [])
            for mode in failures:
                process = run([str(executable), mode])
                assert process.returncode == 134 and 'NOVA-R-' in process.stderr and '模块.nova:1:1' in process.stderr, (ir.name, mode, process.returncode, process.stderr)
            checked += 1
        print(f'{checked} IR modules verified, emitted as x86-64 ELF, and behavior-tested on the host')
        if args.backend and host.stdout.startswith('x86_64-') and 'linux' in host.stdout:
            print('Behavior tests executed the actual LLVM-18 backend objects.')
        if not args.backend:
            print('Code generation used the installed Clang; LLVM-18 backend integration requires --backend.')


if __name__ == '__main__':
    main()
