# Nova LLVM 代码生成后端（M0）

> 文档语言：[简体中文](README.zh-CN.md) | [English](README.md)

仓库 `backend/` 是 `nvc` 项目的第一阶段 **LLVM 代码生成后端**。

- **输入**：已完成 Nova 语言语义 Lowering 的 **LLVM 18 IR**，支持文本格式 `.ll` 和 Bitcode 格式 `.bc`。
- **输出**：面向 **x86-64 Linux** 的 ELF64 可重定位目标文件（`.o`），或汇编文件（`.s`）。
- **实现方式**：复用 LLVM 的指令选择、寄存器分配、汇编输出及目标文件生成能力。

本模块**不负责** Nova 语言语义 Lowering、类型检查、类对象布局设计、运行时/垃圾回收器实现、符号名修饰、Nova ABI 元数据生成或链接。正式 `nvld` 就绪之前，使用 Clang + LLD 完成链接测试。

## 构建和测试

依赖：CMake ≥ 3.20、支持 C++17 的编译器、LLVM **18** 头文件、`llvm-config-18`、LLVM 18 共享库（`libLLVM-18`）、Python 3；运行链接测试还需 Clang 和 LLD。

在 **nvc 仓库根目录** 执行：

```bash
cmake -S backend -B build/backend -DCMAKE_BUILD_TYPE=Release \
  -DLLVM_CONFIG_EXECUTABLE=/path/to/llvm-18/bin/llvm-config
cmake --build build/backend --parallel 2
ctest --test-dir build/backend --output-on-failure
```

## 使用方式

从仓库根目录执行：

```bash
# 将 LLVM IR 生成 ELF .o 目标文件
build/backend/nova-llvm-backend -i input.ll -o input.o

# 将 LLVM IR 生成为 x86-64 汇编文件
build/backend/nova-llvm-backend -i input.ll -o input.s --emit asm

# 可选：使用 LLVM Bitcode 输入
build/backend/nova-llvm-backend -i input.bc -o input.o

# 可选：选择 LLVM 机器码生成优化级别（0、1、2 或 3）
build/backend/nova-llvm-backend -i input.ll -o input.o --opt 2
```

可用 `readelf -r input.o` 查看重定位记录，或用 `objdump -dr input.o` 查看反汇编及重定位信息。

## 中端与后端交接约定

- **目标平台**：`x86_64-unknown-linux-gnu`；默认使用静态重定位模型（static relocation model）及 small code model；可选 `--reloc-model pic` 生成 PIC 对象，链接默认 PIE 可执行文件时可不再需要 `-no-pie`。第一阶段只验证本机 x86-64 Linux 代码生成，不作为跨平台编译器。
- **语义职责**：前端/中端必须在交付 LLVM IR 前正确表达全部 Nova 语义，例如整数溢出 trap、数组越界检查、对象和虚函数表访问、异步功能 Lowering，以及运行时函数调用。
- **IR 检查**：后端拒绝无法解析的 IR、无效模块、与配置不符的目标三元组及明确不匹配的 DataLayout。若输入省略目标三元组或 DataLayout，后端会使用 LLVM `TargetMachine` 的配置补全。
- **ABI 职责**：函数签名、类和对象布局、GC 根约定、符号修饰规则需由前中端与 Runtime 负责人共同确定。后端保留 IR 中已生成的符号定义及外部声明，而不另行发明 Nova ABI。
- **链接器接口**：后端输出标准 ELF `ET_REL` 目标文件（`.o`）。未来 `nvld` 必须支持 LLVM 实际生成的节及重定位类型。
- **优化职责**：`--opt 0..3` 只配置 LLVM **机器码生成阶段**的优化级别；中端的 LLVM IR 优化 Pass 不由本模块重复执行。

详细规范请见：[后端集成接口约定（中文）](interface.zh-CN.md)；[English](interface.md)。

**中端开发者请阅读**：[中后端两种对接方案（文件 + 内存 API）](integration.zh-CN.md)（[English](integration.md)）。现在代码生成逻辑已拆分为可复用静态库 `nova_backend_codegen`（`include/nova/backend/CodeGen.h`、`src/CodeGen.cpp`），`src/main.cpp` 只负责命令行。两种调用方式共用后端核心。

## LLVM IR 回归测试

现有 **18 项后端冒烟和错误处理测试**、来自 **LLVM 18.1.8 官方 CodeGen 测试库的 12 份真实 `.ll` 文件**（10 份 x86-64 适配、2 份验证平台拒绝）、**15 类程序 × 2 个 IR 优化级别的 30 次实际链接运行**，并增加 **20 组 LLVM `llc-18` 目标文件格式/导出符号差分测试**和 **内存 API 实际链接执行测试**。

执行 `ctest --test-dir build/backend --output-on-failure -V` 即可运行全部测试，官方样例已包含在仓库中，测试不需要联网。

详见：[LLVM IR 测试报告与覆盖范围（中文）](testing.zh-CN.md)。

## 后续集成

统一构建入口已可选择加入后端，默认关闭。统一 `nvc` 编译驱动与接口适配仍需后续实现；可选择调用独立后端程序或已有代码生成库，具体方案另行确认。

**当前完成范围**：LLVM IR → ELF `.o` / 汇编 `.s`，以及基于 Clang + LLD 的独立测试。**尚未完成**真实 Nova 源码端到端编译、正式 Runtime 集成或自研 `nvld` 对接。

## Cross-host assembly delivery

The backend initializes LLVM's X86 target explicitly. An LLVM 18 build containing X86 can emit
`x86_64-unknown-linux-gnu` assembly/ELF on another build host, including macOS/arm64.
The supported output target/profile is unchanged. Native execution, linking and differential
acceptance still require an x86-64 Linux environment; these are separate from cross-codegen checks.
See [Nova source-to-assembly benchmark](../benchmarks/end-to-end.md).
