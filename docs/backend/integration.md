# Nova middle-end to LLVM backend integration

[中文详细指南](integration.zh-CN.md)

Both integration options call the **same reusable LLVM 18 codegen library**.

## A. File handoff (recommended initially)

The middle-end fully lowers Nova semantics into valid LLVM 18 `.ll` or `.bc` for `x86_64-unknown-linux-gnu`. The nvc driver starts the standalone backend:

```sh
backend/build/nova-llvm-backend -i main.ll -o main.o
clang-18 -fuse-ld=lld -no-pie main.o -o main
```

The linker command assumes a C-compatible `main` and all required Runtime symbols. The CLI returns nonzero and writes stderr diagnostics on error, and only replaces the output after successful codegen. File handoff can also use the library's `compileIRFile` entry point.

## B. Native in-process LLVM 18 API (implemented, tested)

If the middle-end has an actual `llvm::Module`, link the `nova_backend_codegen` static library and use the [public API](../../backend/include/nova/backend/CodeGen.h):

```cpp
nova::backend::CodeGenOptions options;
if (llvm::Error error =
        nova::backend::emitModuleToFile(module, "main.o", options)) {
    llvm::errs() << llvm::toString(std::move(error)) << "\n";
}
```

`emitModule(module, llvm::raw_pwrite_stream&, options)` accepts caller-managed streams. The [in-process example](../../backend/examples/inprocess.cpp) constructs LLVM IR via IRBuilder and is linked/executed by the automated test. The module is mutated by codegen; its LLVMContext must outlive it, and callers must handle llvm::Error. This API cannot accept a custom IR structure without conversion to an actual LLVM module. Use consistent LLVM 18 headers and libraries.

## Required shared contract

- Triple `x86_64-unknown-linux-gnu`, static relocation model by default, small code model; `--reloc-model pic` selects PIC.
- Matching DataLayout and layouts of source-language objects (the current check compares layout strings exactly).
- ABI-compatible function signatures, names, visibility and Runtime symbols.
- All Nova-specific lowering completed upstream, including traps, GC safety and async.
- Standard x86-64 ELF relocatable objects; static output links via LLD with `-no-pie`, PIC output can link into default PIE.

File handoff is preferable for simple debugging and subprocess fault isolation; the library interface avoids intermediate I/O but creates C++/LLVM dependency and lifecycle coupling. See the [full Chinese guide](integration.zh-CN.md) and [ABI draft](interface.md). Neither approach automatically proves Nova language correctness.
