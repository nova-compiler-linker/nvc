# Nova 后端集成接口约定（草案 v0.1）

> 文档语言：[简体中文](interface.zh-CN.md) | [English](interface.md)

本文定义 `nvc` 前中端、LLVM 后端及未来 Runtime / `nvld` 之间的**第一阶段接口约定**。它不代表所有 Nova ABI 设计问题均已定稿。

## 一、第一阶段已确定的技术约束

- **输入**：LLVM **18** IR 文本或 Bitcode；Nova 语言语义必须在进入代码生成后端之前完成 Lowering。
- **目标平台**：Linux x86-64（GNU 环境，ELF64）。
- **输出**：每个编译单元生成一个 ELF 可重定位目标文件（`.o`）；支持可选的汇编输出（`.s`）。
- **目标机器配置**：通用 CPU（`generic`）、默认静态重定位模型（static relocation model）、small code model；可选 PIC。
- **开发阶段的链接方式**：使用 Clang 18 + LLD，可通过 `-fuse-ld=lld -no-pie` 指定测试链接方式。
- **后端职责边界**：不执行 Nova 专用 Lowering，也不负责中端的 LLVM IR 优化 Pass。

## 二、中端输出 LLVM IR 的要求

1. LLVM 模块必须通过 `llvm::verifyModule` 验证。
2. 若模块显式声明 Target Triple，规范化后的值必须与所配置的目标三元组相同。
3. 若模块显式声明 DataLayout，必须与目标机器生成的完整 DataLayout 一致。
4. 所有 Runtime 调用都必须在 IR 中声明，并遵循团队约定的 ABI。
5. 前端/中端应在进入代码生成阶段前完成与 Nova 语义有关的 Lowering，包括：
   - 整数溢出、边界错误等 trap；
   - 数组、字符串的操作与内存表示；
   - 虚函数派发；
   - GC 安全点及相关根管理约定；
   - `async` / `await`、生成器及结构化并发作用域退出时的任务等待。
6. 前端/中端须生成全局唯一的修饰后符号名，能够区分所有允许的重载签名；不能因数组类型编码被简化而使不同重载产生相同的链接符号。

**注意**：后端只负责验证和生成机器码，不会自动补齐 Nova 特有的安全检查、对象语义或协程调度功能。

## 三、仍需与 Runtime 和 nvld 共同确定的 ABI 事项

以下项目仍为**待决策或待实现的接口问题**，不可视为已经完成：

1. 与 C 运行时兼容的程序入口适配层、Nova `main` 的调用和退出码处理。
2. 各 Nova Runtime 函数的命名、符号可见性及稳定函数签名。
3. 类对象与虚函数表、字符串、数组和引用的精确内存布局。
4. GC 安全点、根对象的发现机制，以及挂起任务帧的 GC 根管理。
5. 交给 `nvld` 的 Nova 专用元数据，例如候选的 `.nvmeta`；格式尚未确定。
6. 用 `readelf -r` 检查 LLVM 实际输出后，约定 `nvld` 必须支持的重定位类型。
7. PIC / PIE：`--reloc-model pic` 已支持 PIC 对象与默认 PIE 链接；共享库支持仍不纳入 v0.1 范围。

## 四、第一阶段验收标准

1. 单模块：`main.ll → main.o → app`，程序退出码为 42。
2. 跨模块：`math.o + main.o → app`，程序退出码为 42。
3. 汇编输出：能够生成包含可识别 x86-64 函数的 `.s` 文件。
4. 无效 IR、错误的 Target Triple 或 DataLayout：应报错且返回非零退出状态。
5. 可以直接接受 LLVM Bitcode（`.bc`）输入。

当前自动化测试还包含虚函数表形式的间接调用、原生 Runtime 符号链接等场景。它们证明后端能够处理相应的底层 LLVM IR 和链接流程，但**不等同于完整实现了 Nova 的继承、运行时或异步语言语义**。

两种对接方案：[LLVM IR 文件交接与内存模块 C++ API](integration.zh-CN.md)。

返回：[后端使用说明（中文）](README.zh-CN.md) | [English](README.md)。
