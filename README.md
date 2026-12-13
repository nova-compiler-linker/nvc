<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/brand/png/nova-lockup-horizontal-white.png">
    <img src="assets/brand/png/nova-lockup-horizontal-color.png" width="360" alt="Nova">
  </picture>
</p>

<h1 align="center">NVC · Nova 编译器</h1>

<p align="center">自研前端与中端，LLVM 18 后端，输出 x86-64 Linux 汇编与 ELF 目标文件。</p>

<p align="center">
  <a href="https://github.com/nova-compiler-linker/nvc/actions/workflows/ci.yml"><img src="https://img.shields.io/badge/workflow-GitHub%20Actions-2088FF" alt="GitHub Actions"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache--2.0-blue" alt="License"></a>
  <img src="https://img.shields.io/badge/C%2B%2B-17-blue" alt="C++17">
</p>

NVC 将 Nova 源码编译为已校验的 LLVM IR、交付清单、x86-64 Linux 汇编与 ELF 目标文件。前端完成词法、语法、语义分析与 Typed AST；中端提供自研 IR、语义 lowering、36 项 Pass 与交付验证；后端基于 LLVM 18 生成目标代码。`runtime/` 提供 `nova_runtime`：非移动 mark-sweep GC、格式化 I/O、借用与协作式任务/流。

## 亮点

- **自研前端**：C++17 实现，UTF-8 源位置、可替换语言包与稳定诊断编号。
- **自研中端**：LLVM 风格 IR、SSA、36 项优化 Pass、运行时 ABI 与交付校验。
- **端到端**：真实 Nova 源码经统一 `nvc` 入口生成 IR、清单、汇编与 ELF 目标文件。

## 快速开始

```sh
git clone https://github.com/nova-compiler-linker/nvc.git
cd nvc
cmake --preset clang-debug
cmake --build --preset clang-debug --parallel
ctest --preset clang-debug
./build/clang-debug/nvc --help
```

默认构建前端、中端与诊断模块；启用 LLVM 18 后端时配置 `-DNVC_BUILD_BACKEND=ON`。

## 文档

[文档索引](docs/README.md) · [语言规范](docs/spec/README.md) · [前端设计](docs/frontend/design.md) · [中端与 Pass](docs/middle-end/README.md) · [后端说明](docs/backend/README.zh-CN.md) · [Benchmark](docs/benchmarks/performance.md) · [发布与 CI](docs/releases.md)

## 许可证

[Apache-2.0](LICENSE) · [NOTICE](NOTICE)
