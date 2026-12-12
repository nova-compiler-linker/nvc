# Nova code generation

[NVC backend documentation](../docs/backend/README.md) · [简体中文](../docs/backend/README.zh-CN.md)

The existing LLVM backend remains the default. The independent backend is
selected explicitly with `nova-native-backend` or `--engine native`. It
targets the static, small-code-model Linux GNU x86-64 profile. It uses
LLVM 18 to read/verify LLVM IR and for target-independent analyses, but not to
select, allocate, encode, assemble or write native machine code.

## Build and use

From the NVC repository root, with LLVM 18 development files (including
the X86 target) and CMake available:

```sh
cmake -S . -B build/native -DNVC_BUILD_BACKEND=ON -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=clang++ -DLLVM_CONFIG_EXECUTABLE=/path/to/llvm-config-18
cmake --build build/native --parallel
ctest --test-dir build/native --output-on-failure
```

A standalone build uses `cmake -S backend`. Provide
`-DNVC_NATIVE_TEST_RUNTIME=/path/to/libnova_runtime.a` to include the
real-Runtime GC tests in that configuration. In a top-level build they use
the existing `nova_runtime` target. The ABI, differential and executable ELF
suites run on Linux x86-64 and use a local C compiler/assembler and binutils.

The existing driver accepts the new executable with
`--backend /absolute/path/to/nova-native-backend --backend-opt 2`.
For a standalone file:

```sh
build/native/backend/nova-native-backend -i app.ll -o app.o --opt 2
build/native/backend/nova-native-backend -i app.ll -o app.s --emit asm --opt 2
```

Both engines accept LLVM 18 textual IR/bitcode and validate the target and
declared DataLayout. They validate the version, target, Runtime ABI, optional
layout and byte-exact FNV-1a fingerprint of a supplied manifest. Provide
`--manifest FILE` or use a sibling `app.ll.json` or `app.manifest.json`. Use
`--require-manifest` to reject missing manifests in scripted handoffs. Existing
standalone IR and the driver's `--emit=obj` protocol can still omit one. Empty
manifest layout means unspecified; nonempty layouts must match the selected
engine's layout, not the build host. Native accepts the Nova layout and the exact LLVM 18
variant with explicit i128 alignment; a manifest and IR with contradictory
explicit layouts are rejected. The API is available through
`CodeGenOptions::engine = Engine::Native`; pairing is a CLI operation.
Failed validation or emission does not replace an existing output file.

## Implementation and boundary

- `MachineIR` selects macro-operations, tracks register classes, clobbers,
  memory barriers and PHI edge copies, and verifies CFG/operation invariants.
  `RegisterAllocator` analyzes segmented live ranges, checks physical
  interference, and treats calls as clobber boundaries. `FrameLayout` keeps
  addressable objects (including Runtime-visible root addresses) separate
  from reusable spill homes and parallel-copy scratch.
- `SysV` lays out the **lowered LLVM signatures**, including integer/SSE
  argument and return pieces. An uncoerced Nova descriptor may straddle
  the register/stack boundary; this is not the same input as a C aggregate
  coerced by Clang into scalar parameters or an explicit `byval` parameter.
  It supports the Nova two-word String/Array descriptors and scalar
  register/stack arguments, mixed INTEGER/SSE pairs, indirect calls, and
  explicit first-pointer `sret` on a void signature. Explicit `byval` uses
  a caller stack copy (1–65,536 bytes, alignment up to 16); the callee sees
  its address. The native backend is not a generic C frontend ABI classifier.
- `X86`, `TextLayout`, and `Elf` encode instructions, relax branches,
  rebase aligned symbols and relocations, and write relocatable ELF64.
  Writable zero-fill globals use `.bss`/`SHT_NOBITS` instead of file payloads.
  Both assembly and direct object outputs can be linked. The object binder
  adds `.nova.abi`; NVLD and NVP are not reimplemented here.
- `--opt 0` keeps stack homes for the semantic baseline. `--opt 1` enables
  segmented allocation; `--opt 2` adds weighted block layout and
  optimizations including cold-only spills where proven safe, strength
  reduction and branch relaxation. `--opt 3` adds call-aware use of
  caller-saved registers and bounded dependency scheduling. Use
  `--native-trace` for layout and allocation diagnostics.
- The native profile does **not** claim support for all valid LLVM IR:
  PIC/PIE, other targets, TLS, arbitrary vector/atomic operations, EH,
  variadic calls, general direct aggregate signatures, dynamic or
  over-aligned stack allocations and debug/unwind generation are outside
  this implementation. Unsupported inputs fail with an error; there is
  no silent switch to LLVM. Stack frames are limited to 16 MiB and
  alignment to 16 bytes, with page-by-page reservation for large frames
  and byval call areas. Global alignment is limited to 4096 bytes,
  with 64 MiB per initialized section and `INT32_MAX` zero-fill limit.

## Real toolchain validation

Run the repository's existing `tests/e2e/run_e2e.py` with the native
executable, a real GNU SDK, the matching Runtime interface and NVLD binaries
(see [test preparation](../tests/e2e/README.md)). The additional
`backend/tests/test_native_nova.py` suite also checks a cross-module
descriptor at GPR/stack pressure, actual Nova arrays, and async/stream roots
under forced GC. Pass `--peer-backend PATH` for the mixed-codegen module test
in both directions; it compiles and binds the original Nova units, not
substitute IR. The contract tests independently include C and handwritten IR
interoperation and expected-value oracles. Use
`backend/tests/run_native_corpus.py --help` to reproduce the plain/optimized
corpus at each native optimization level. The Runtime and toolchain tests are distinct from the small assembly/link unit fixtures.
