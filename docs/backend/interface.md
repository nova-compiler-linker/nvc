# Nova backend integration contract (draft v0.1)

See [file and in-process integration guide](integration.md) ([中文](integration.zh-CN.md)).

Documentation: [English](interface.md) | [简体中文](interface.zh-CN.md)

## Frozen for the first milestone

- Input: LLVM 18 bitcode/text with fully lowered Nova semantics.
- Target: Linux x86-64 (GNU environment, ELF64).
- Output: one relocatable ELF object per compilation unit; optional assembly.
- Machine: generic CPU, static relocation by default (optional PIC), small code model.
- External linker for development: clang-18 with LLD (`-fuse-ld=lld -no-pie`).
- The codegen backend does not perform language-specific lowering or IR optimizer passes.

## Input rules

- The module must pass `llvm::verifyModule`.
- Target triple, if present, must normalize to the configured target.
- DataLayout, if present, must match the target machine's complete DataLayout.
- All runtime calls must be declared in IR with the agreed ABI.
- The Nova front/middle-end must lower traps, arrays, strings, virtual calls,
  GC safety points, async/generators and lexical joins before codegen.
- The Nova front/middle-end must generate globally unique mangled symbols
  including complete overload distinctions, avoiding erased array signatures.

## ABI topics to confirm together with runtime/nvld

1. C-compatible entry shim, Nova `main` and exit code handling.
2. Naming, visibility, and stable signatures of all Nova runtime functions.
3. Exact class/vtable, string, array and reference layouts.
4. GC safety points, root discovery, suspended-task frame roots.
5. Metadata handoff for `nvld` (e.g. `.nvmeta`; format not yet fixed).
6. Reproducible supported relocation types as seen in `readelf -r`.
7. PIC/PIE: `--reloc-model pic` supports PIC objects and default-PIE links; shared library support remains deferred for v0.1.

## Definition of done

1. Single-module `main.ll -> main.o -> app` (exit status 42).
2. Cross-module `math.o + main.o -> app` (exit status 42).
3. Assembly output produces recognizable x86-64 functions.
4. Invalid IR / incorrect triple / DataLayout are rejected with nonzero exit.
5. LLVM bitcode input is accepted.
