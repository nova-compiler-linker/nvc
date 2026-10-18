#!/usr/bin/env python3
"""Component-only diagnostics: AST/source -> IR and independent host execution."""
import argparse
import json
import pathlib
import platform
import hashlib
import statistics
import subprocess
import tempfile
import struct
from kernels import source as nova_source


def run(argv):
    result = subprocess.run([str(a) for a in argv], capture_output=True, text=True, timeout=120)
    if result.returncode:
        raise RuntimeError(f'{argv[0]} failed ({result.returncode}): {result.stderr}')
    return result.stdout


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--driver', required=True)
    parser.add_argument('--clang', required=True)
    parser.add_argument('--llvm-as', required=True)
    parser.add_argument('--source', action='store_true', help='generate and compile real Nova source kernels')
    parser.add_argument('--output', type=pathlib.Path, required=True)
    parser.add_argument('--iterations', type=int, default=7)
    parser.add_argument('--size', type=int, default=32)
    parser.add_argument('--calls', type=int, default=10000)
    args = parser.parse_args()
    if not (1 <= args.iterations <= 1000 and 1 <= args.size <= 96 and 1 <= args.calls <= 1000000):
        parser.error('iterations=1..1000, size=1..96, calls=1..1000000 required')
    args.output.mkdir(parents=True, exist_ok=True)
    host = run([args.clang, '-dumpmachine']).strip()
    report = {'schema': 1, 'host': platform.platform(), 'execution_target': host,
              'clang': run([args.clang, '--version']).splitlines()[0],
              'scope': ('Nova source/frontend/lowering/pass timings and host scalar execution; test Runtime only' if args.source else 'typed-AST lowering/pass timings and host scalar execution; no frontend or production Runtime'),
              'cases': []}
    project = pathlib.Path(__file__).resolve().parent.parent
    report['source_revision'] = run(['git', '-C', project, 'rev-parse', 'HEAD']).strip()
    report['source_dirty'] = bool(run(['git', '-C', project, 'status', '--porcelain']).strip())
    report['driver_sha256'] = hashlib.sha256(pathlib.Path(args.driver).read_bytes()).hexdigest()
    report['runtime_fixture_sha256'] = hashlib.sha256((project/'tests/lowering/RuntimeFixture.cpp').read_bytes()).hexdigest()
    report['kernel_sha256'] = hashlib.sha256((project/'benchmarks/middle_bench.cpp').read_bytes()).hexdigest()
    report['machine'] = platform.machine()
    fixture = project/'tests/lowering/RuntimeFixture.cpp'
    references = {'range_sum': 'return n*(n-1)/2;',
                  'branch_chain': f'return n<0?0:n>{args.size}?{args.size}:n;',
                  'call_chain': f'return n+{args.size};'}
    for name, reference in references.items():
        source_args = []
        source_digest = None
        if args.source:
            code = nova_source(name, args.size)
            source_file = args.output/(name+'.nova')
            source_file.write_text(code)
            source_digest = hashlib.sha256(source_file.read_bytes()).hexdigest()
            source_args = ['--source', source_file]
        result = json.loads(run([args.driver, '--case', name, '--size', args.size,
                                 '--iterations', args.iterations, '--output', args.output, *source_args]))
        if args.source:
            result['source_sha256'] = source_digest
        executions = {}
        for variant in ['before', 'after']:
            ir = args.output/(name + ('.before.ll' if variant == 'before' else '.ll'))
            with tempfile.TemporaryDirectory(prefix='nvc-bench-') as temporary:
                temporary = pathlib.Path(temporary)
                run([args.llvm_as, ir, '-o', temporary/'verified.bc'])
                obj = temporary/'target.o'
                run([args.clang, '-target', 'x86_64-unknown-linux-gnu', '-c', ir, '-o', obj])
                header = obj.read_bytes()[:20]
                if header[:5] != b'\x7fELF\x02' or struct.unpack_from('<H', header, 18)[0] != 62:
                    raise RuntimeError('delivery codegen did not emit x86-64 ELF')
                local = temporary/'host.ll'
                local.write_text(ir.read_text().replace('target triple = "x86_64-unknown-linux-gnu"', f'target triple = "{host}"'))
                harness = temporary/'harness.cpp'
                harness.write_text('''#include <chrono>
#include <cstdint>
#include <iostream>
extern "C" int entry(int);
static int reference(int n){'''+reference+'''}
int main(){
  for(int n=0;n<=96;++n)if(entry(n)!=reference(n))return 1;
  volatile std::int64_t checksum=0;
  auto start=std::chrono::steady_clock::now();
  for(int i=0;i<'''+str(args.calls)+''';++i)checksum+=entry(i%97);
  auto end=std::chrono::steady_clock::now();
  std::int64_t expected=0;for(int i=0;i<'''+str(args.calls)+''';++i)expected+=reference(i%97);
  if(checksum!=expected)return 2;
  std::cout<<std::chrono::duration<double,std::nano>(end-start).count()/'''+str(args.calls)+'''<<" "<<checksum;
}''')
                executable = temporary/'program'
                run([args.clang, '-O0', '-std=c++17', '-I', fixture.parent.parent.parent/'include', local, harness, fixture, '-o', executable])
                run([executable])  # correctness plus execution warmup, excluded
                samples = [run([executable]).split() for _ in range(args.iterations)]
                checksums = {int(sample[1]) for sample in samples}
                if len(checksums) != 1:
                    raise RuntimeError('unstable benchmark result')
                executions[variant] = {'elf_object_bytes': obj.stat().st_size,
                                       'median_ns_per_call': statistics.median(float(s[0]) for s in samples),
                                       'samples_ns_per_call': [float(s[0]) for s in samples],
                                       'checksum': checksums.pop(), 'calls_per_sample': args.calls,
                                       'validation_inputs': 'every integer 0..96', 'host_codegen_opt': 0}
        if executions['before']['checksum'] != executions['after']['checksum']:
            raise RuntimeError('optimization changed observable output')
        result['host_execution'] = executions
        report['cases'].append(result)
    destination = args.output/'results.json'
    destination.write_text(json.dumps(report, ensure_ascii=False, indent=2)+'\n')
    print(f'3 kernels validated before/after optimization; results: {destination}')


if __name__ == '__main__':
    main()
