# Nova LLVM codegen backend (M0)

Documentation: [English](README.md) | [简体中文](README.zh-CN.md)

This folder is the initial **LLVM code-generation backend** of `nvc`.
Input: fully lowered **LLVM 18 IR** (`.ll` textual or `.bc` bitcode).
Output: **x86-64 Linux ELF64 relocatable object** (`.o`), or assembly (`.s`).

The backend reuses LLVM's existing instruction selection, register allocation,
assembly and object emission. It does **not** implement Nova language lowering,
type checking, class layouts, runtime/GC, name mangling, object ABI metadata,
or linking. Until `nvld` is ready, tests use Clang + LLD.

## Build and test

Requirements: CMake >= 3.20, C++17 compiler, LLVM **18** headers,
`llvm-config-18`, the shared `libLLVM-18` library, Python 3 and
Clang + LLD for execution smoke tests.

~~~sh
cmake -S backend -B build/backend -DCMAKE_BUILD_TYPE=Release \
  -DLLVM_CONFIG_EXECUTABLE=/path/to/llvm-18/bin/llvm-config
cmake --build build/backend --parallel 2
ctest --test-dir build/backend --output-on-failure
~~~

~~~sh
build/backend/nova-llvm-backend -i input.ll -o input.o
build/backend/nova-llvm-backend -i input.ll -o input.s --emit asm
~~~

To inspect generated relocations: `readelf -r input.o` and `objdump -dr input.o`.

## Additional IR regression coverage

The test suite now includes **12 unmodified `.ll` files from LLVM 18.1.8's official X86 CodeGen regression tests** (10 supported-target positive cases and 2 expected triple rejections). For supported files, it emits ELF objects at codegen levels 0–3 and assembly. A separate suite compiles **15 diverse C programs into LLVM 18 IR at both `-O0` and `-O2`**, then feeds that IR to the Nova backend, links via LLD, and checks the executed result (**30 runs**). All official IR files are checked in so testing is offline and reproducible.

The suite also includes 18 CLI smoke/error-handling checks, 20 `llc-18` differential comparisons of ELF format and exported symbols, and an in-process `llvm::Module` API execution test. These tests do not execute the upstream `lit/FileCheck` assembly patterns, compare all target-file bytes, or prove Nova-specific lowering/ABI correctness. See [test provenance and license](../../backend/tests/upstream/README.md) and [detailed Chinese test report](testing.zh-CN.md).

## Integration contract

- **Target**: `x86_64-unknown-linux-gnu`, static relocation model by default, small code model; `--reloc-model pic` selects PIC for default-PIE links.
  Currently tested on native Linux x86-64 (not a cross-compiler).
- **Ownership**: front/middle-end are responsible for **all Nova semantics** before
  LLVM IR enters this component: overflow traps, bounds checks, object/vtable
  accesses, async lowering and runtime calls.
- **IR validation**: parse errors, malformed modules, mismatched target triples
  and explicit DataLayout mismatches are rejected; absent layout/triple are
  completed from LLVM's `TargetMachine`.
- **No language ABI invention**: front/middle-end and runtime owners must freeze
  the Nova function signatures, object layout, GC root protocol and mangled names.
  This tool will preserve their emitted declarations/definitions.
- **Linker handoff**: standard ELF `ET_REL` (`.o`); a future `nvld` must
  support the actual relocations and sections used by LLVM.
- **Optimizations**: `--opt 0..3` adjusts LLVM **codegen** optimization only;
  IR optimizations belong to the middle-end and are not rerun here.

See [interface agreement](interface.md) and [integration guide for file and in-process APIs](integration.md) ([中文](integration.zh-CN.md)). Codegen is now exposed through the reusable `nova_backend_codegen` static library (`include/nova/backend/CodeGen.h`, `src/CodeGen.cpp`), while `src/main.cpp` is a thin CLI. The [in-process example](../../backend/examples/inprocess.cpp) is built and tested.

## Planned integration

The future `nvc` driver can invoke this executable or extract its code-generation
implementation behind a backend interface. The main branch currently has no
integrated compiler driver; integration should be coordinated with the front/middle-end
owners without duplicating argument parsing or target configuration.

## Cross-host assembly delivery

The backend initializes LLVM's X86 target explicitly. An LLVM 18 build containing X86 can emit
`x86_64-unknown-linux-gnu` assembly/ELF on another build host, including macOS/arm64.
The supported output target/profile is unchanged. Native execution, linking and differential
acceptance still require an x86-64 Linux environment; these are separate from cross-codegen checks.
See [Nova source-to-assembly benchmark](../benchmarks/end-to-end.md).
