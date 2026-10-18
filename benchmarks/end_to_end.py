#!/usr/bin/env python3
"""Measure the actual Nova CLI -> manifest bridge -> LLVM-18 x86 assembly pipeline."""
import argparse
import hashlib
import json
import pathlib
import platform
import statistics
import struct
import subprocess
import sys
import time

from kernels import NAMES, source, reference

PASSES = ['mem2reg', 'instcombine', 'simplifycfg', 'sccp', 'gvn', 'dce', 'verify']
TARGET = 'x86_64-unknown-linux-gnu'


def run(command):
    result = subprocess.run([str(x) for x in command], capture_output=True, text=True, timeout=120)
    if result.returncode:
        raise RuntimeError(f'{command[0]} failed ({result.returncode}): {result.stdout}\n{result.stderr}')
    return result.stdout


def digest(path):
    return hashlib.sha256(pathlib.Path(path).read_bytes()).hexdigest()


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--compiler', required=True, type=pathlib.Path)
    p.add_argument('--backend', required=True, type=pathlib.Path)
    p.add_argument('--llvm-bin', required=True, type=pathlib.Path)
    p.add_argument('--host-clang', required=True, help='compiler for independent host-only behavior checks')
    p.add_argument('--output', required=True, type=pathlib.Path)
    p.add_argument('--iterations', type=int, default=7)
    p.add_argument('--warmup', type=int, default=2)
    p.add_argument('--size', type=int, default=32)
    p.add_argument('--calls', type=int, default=10000)
    args = p.parse_args()
    if not (1 <= args.iterations <= 1000 and 0 <= args.warmup <= 100 and 1 <= args.size <= 96 and 1 <= args.calls <= 1000000):
        p.error('iterations=1..1000, warmup=0..100, size=1..96, calls=1..1000000 required')
    args.output.mkdir(parents=True, exist_ok=True)
    args.output = args.output.resolve()
    args.compiler = args.compiler.resolve();args.backend = args.backend.resolve()
    llvm = args.llvm_bin.resolve()
    llvm_version = run([llvm/'llvm-config', '--version']).strip()
    if not llvm_version.startswith('18.'):
        raise ValueError('actual LLVM 18 tools are required')
    help_text = run([args.backend, '--help'])
    if 'LLVM 18.' not in help_text:
        raise ValueError('backend must report actual LLVM 18')
    root = pathlib.Path(__file__).resolve().parents[1]
    host = run([args.host_clang, '-dumpmachine']).strip()
    runtime = root/'tests/lowering/RuntimeFixture.cpp'
    report = {'schema': 1, 'scope': 'Nova source -> nvc frontend/middle -> manifest bridge -> actual LLVM 18 x86-64 Linux assembly',
              'target': TARGET, 'host': platform.platform(), 'llvm_version': llvm_version,
              'backend_sha256': digest(args.backend), 'compiler_sha256': digest(args.compiler),
              'runtime_fixture_sha256': digest(runtime), 'source_revision': run(['git','-C',root,'rev-parse','HEAD']).strip(),
              'source_dirty': bool(run(['git','-C',root,'status','--porcelain']).strip()),
              'host_clang': run([args.host_clang, '--version']).splitlines()[0],
              'benchmark_script_sha256': digest(__file__), 'kernel_generator_sha256': digest(root/'benchmarks/kernels.py'),
              'bridge_sha256': digest(root/'tools/backend_bridge.py'),
              'iterations': args.iterations, 'warmup': args.warmup, 'size': args.size,
              'timing_scope': 'wall-clock CLI pipeline including process startup, file I/O and manifest validation; assembly verification excluded',
              'target_execution': False, 'behavior_execution_target': host,
              'runtime': 'test substitute, not production Runtime', 'cases': []}
    # This host-only reference check is separate from the measured target pipeline.
    runtime_obj = args.output/'test-runtime.host.o'
    run([args.host_clang,'-std=c++17','-I',root/'include','-c',runtime,'-o',runtime_obj])
    for name in NAMES:
        file = args.output/(name+'.nova');file.write_text(source(name,args.size))
        record = {'case':name,'source':file.name,'source_sha256':digest(file),'variants':{}}
        for optimized in [False, True]:
            label = 'optimized' if optimized else 'unoptimized'
            prefix = args.output/(name+'.'+label)
            ir = pathlib.Path(str(prefix)+'.ll');manifest=pathlib.Path(str(prefix)+'.json');assembly=pathlib.Path(str(prefix)+'.s')
            compile_command=[args.compiler,'--target',TARGET,'--manifest',manifest,'-o',ir,file]
            if optimized:
                for item in PASSES:compile_command+=['--pass',item]
            backend_command=[sys.executable,root/'tools/backend_bridge.py','--backend',args.backend,
                             '--input',ir,'--manifest',manifest,'--output',assembly,'--emit','asm','--opt','0']
            # Validate the reference result before collecting any timing sample.
            run(compile_command);run(backend_command)
            verified_assembly_hash = digest(assembly)
            data=json.loads(manifest.read_text());exports=[e for e in data['exports'] if e['signature']=='i32(i32)']
            if len(exports)!=1:raise RuntimeError('kernel must export exactly one int(int) entry')
            symbol=exports[0]['symbol']
            # Verify real LLVM-18 assembly can be assembled for the selected target.
            run([llvm/'llvm-as',ir,'-o',pathlib.Path(str(prefix)+'.bc')])
            obj=pathlib.Path(str(prefix)+'.o')
            run([llvm/'clang','-target',TARGET,'-c',assembly,'-o',obj])
            header=obj.read_bytes()[:20]
            if header[:5]!=b'\x7fELF\x02' or struct.unpack_from('<H',header,18)[0]!=62:
                raise RuntimeError('assembly did not produce x86-64 ELF')
            symbols=run([llvm/'llvm-nm','--defined-only',obj])
            if symbol not in symbols:raise RuntimeError('missing exported kernel in assembled object')
            # Compare independently to the backend's direct object emission.
            direct=pathlib.Path(str(prefix)+'.direct.o')
            direct_command=backend_command.copy();direct_command[direct_command.index('--output')+1]=direct;direct_command[direct_command.index('--emit')+1]='obj'
            run(direct_command)
            disassembly=run([llvm/'llvm-objdump','-d','--no-show-raw-insn',obj])
            direct_disassembly=run([llvm/'llvm-objdump','-d','--no-show-raw-insn',direct])
            # File headers contain distinct paths; compare instruction text after .text.
            def instructions(text):return text.split('Disassembly of section .text:',1)[-1]
            if instructions(disassembly)!=instructions(direct_disassembly):
                raise RuntimeError('assembled and direct backend instruction streams differ')
            pathlib.Path(str(prefix)+'.disassembly.txt').write_text(disassembly)
            host_ir=pathlib.Path(str(prefix)+'.host.ll')
            host_ir.write_text(ir.read_text().replace('target triple = "'+TARGET+'"','target triple = "'+host+'"')+
                '\ndefine i32 @entry(i32 %n) {\n %r = call i32 @"'+symbol+'"(i32 %n)\n ret i32 %r\n}\n')
            harness=pathlib.Path(str(prefix)+'.harness.cpp')
            harness.write_text('#include <cstdint>\n#include <iostream>\nextern "C" int entry(int);\nstatic int reference(int n){'+reference(name,args.size)+'}\nint main(){for(int n=0;n<=96;++n)if(entry(n)!=reference(n))return 1;std::int64_t actual=0,expected=0;for(int i=0;i<'+str(args.calls)+';++i){actual+=entry(i%97);expected+=reference(i%97);}if(actual!=expected)return 2;std::cout<<actual;}')
            executable=pathlib.Path(str(prefix)+'.host')
            run([args.host_clang,'-O0','-std=c++17',host_ir,harness,runtime_obj,'-o',executable])
            checksum=int(run([executable]).strip())
            samples=[];hashes={verified_assembly_hash}
            for index in range(args.warmup+args.iterations):
                start=time.perf_counter_ns();run(compile_command);middle=time.perf_counter_ns();run(backend_command);end=time.perf_counter_ns()
                hashes.add(digest(assembly))
                if index>=args.warmup:
                    samples.append({'source_to_ir_ms':(middle-start)/1e6,'validated_ir_to_assembly_ms':(end-middle)/1e6,'end_to_end_ms':(end-start)/1e6})
            if len(hashes)!=1:raise RuntimeError('nondeterministic assembly for '+name)
            record['variants'][label]={'assembly':assembly.name,'assembly_sha256':digest(assembly),'assembly_bytes':assembly.stat().st_size,
                'elf_object':obj.name,'elf_object_bytes':obj.stat().st_size,'backend_codegen_opt':0,
                'passes':PASSES if optimized else [],'samples':samples,
                'medians':{key:statistics.median(sample[key] for sample in samples) for key in samples[0]},
                'host_reference_inputs':'every integer 0..96','host_checksum':checksum}
            print(f'{name} {label}: real LLVM-18 assembly, ELF and host reference checks passed',flush=True)
        if record['variants']['unoptimized']['host_checksum']!=record['variants']['optimized']['host_checksum']:
            raise RuntimeError('optimization changed behavior')
        report['cases'].append(record)
    destination=args.output/'results.json';destination.write_text(json.dumps(report,ensure_ascii=False,indent=2)+'\n')
    print('Actual Nova-to-assembly benchmark complete: '+str(destination))


if __name__=='__main__':main()
