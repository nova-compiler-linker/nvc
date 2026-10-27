# Nova 中后端对接指南：两种实际可用方案（v0.2）

> 给中端开发者；[English summary](integration.md) · [公开头文件](../../backend/include/nova/backend/CodeGen.h) · [直接传递 llvm::Module 的示例](../../backend/examples/inprocess.cpp)。

## 通用输入契约

无论采用哪种方案，中端必须生成**合法、已经完整 Lowering Nova 语义的 LLVM 18 IR**。后端不会补充有符号整数溢出 trap、越界检查、类/虚函数语义、GC 根、async 状态机或 Runtime 函数调用。

- 目标三元组：`x86_64-unknown-linux-gnu`，CPU 默认 `generic`，默认 Static relocation、Small code model；可用 `--reloc-model pic` 选择 PIC。输出 ELF64 `ET_REL` 目标文件 `.o`，或汇编 `.s`。
- `target datalayout` 可以省略，此时由 LLVM 18 目标机器补全；如果提供，当前实现要求其**完整字符串与目标机器严格相同**。即使不填写，双方也必须基于一致的对象大小、字段偏移及对齐规则。
- 模块需能通过 LLVM `verifyModule`，但这**不保证** Nova 语义、对象布局、函数 ABI 或符号命名正确。
- 函数调用约定、Runtime 函数签名、符号修饰、类/数组/字符串布局及 GC/异步协议需由中端、Runtime、链接器各方统一确认，详见[ABI 草案](interface.zh-CN.md)。
- `phi`、`getelementptr`、`call` 和 LLVM `llvm.*` intrinsic 仍然是正常 IR；“完全 Lowering”不意味着这些指令必须消失。

## 方案 A：以 .ll/.bc 文件交接（当前推荐）

```text
前中端 → main.ll / main.bc → nova-llvm-backend → main.o → LLD / nvld → 可执行文件
```

中端输出 LLVM 18 IR 文本 `.ll` 或 Bitcode `.bc`，编译器驱动调用独立后端进程：

```bash
cmake -S backend -B backend/build -DCMAKE_BUILD_TYPE=Release
cmake --build backend/build --parallel 2
backend/build/nova-llvm-backend -i main.ll -o main.o --opt 0

# 示例仅适用于具有兼容 C ABI main 且外部符号已满足的 IR
clang-18 -fuse-ld=lld -no-pie main.o -o main
```

成功退出码为 0，失败为非零，stderr 输出诊断；后端使用同目录临时文件，只有成功时才原子替换目标路径，不因普通输入错误损坏既有 `.o`。

优点：构建和进程解耦、可独立复现测试和保留中间 IR、LLVM fatal error 与编译器驱动隔离。代价：文件 IO 和进程启动开销。

文件交接也可以不创建子进程：C++ 驱动可调用库函数 `compileIRFile(input, output, options)`。

## 方案 B：内存中的原生 llvm::Module（已实现、已测试）

若中端直接构建或转换得到**真正的 LLVM 18 `llvm::Module`**，可以链接静态库 `nova_backend_codegen`：

```cpp
#include "nova/backend/CodeGen.h"
#include "llvm/IR/Module.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/raw_ostream.h"
#include <utility>

nova::backend::CodeGenOptions options;
options.triple = "x86_64-unknown-linux-gnu";
options.output_kind = nova::backend::OutputKind::Object;

if (llvm::Error error =
        nova::backend::emitModuleToFile(module, "main.o", options)) {
    llvm::errs() << llvm::toString(std::move(error)) << "\n";
    // 报错并停止当前编译任务
}
```

这**不是设计中的伪 API**，而是已实现的公开接口。在 [`examples/inprocess.cpp`](../../backend/examples/inprocess.cpp) 中有通过 `llvm::IRBuilder` 直接构建模块、生成目标文件并由测试链接运行的实际案例。

同一头文件还提供：

- `emitModule(llvm::Module &, llvm::raw_pwrite_stream &, options)`：直接写入调用者持有的输出流（调用者负责流生命周期及 IO 错误检查）。
- `emitModuleToFile(llvm::Module &, output_path, options)`：写入磁盘目标文件。
- `compileIRFile(input_path, output_path, options)`：读取 `.ll/.bc`，但不启动后端子进程。

模块的 `LLVMContext` 生命周期必须覆盖 `Module`；代码生成会修改模块，不应当作不可变的原始 IR 反复使用。必须处理返回的 `llvm::Error`。C++ 集成需要一致的 LLVM 18 头文件/ABI/链接库，不能将项目自定义的 IR 类直接当成 `llvm::Module`，也不要并发修改同一个 LLVMContext/Module。

若宿主统一构建中已定义 `nvc` target，可按需整合：

```cmake
add_subdirectory(backend)
target_link_libraries(nvc PRIVATE nova_backend_codegen)
```

以上 CMake 是**未来集成示意**，不代表当前已存在完整的 `nvc` 驱动。优点是减少序列化、方便内存/诊断集成；代价是 C++ 和 LLVM 版本依赖更紧密，内部 fatal error 可能直接退出宿主进程。

## 对比和实施建议

| 维度 | A：文件方式 | B：C++ 库方式 |
|---|---|---|
| 当前实现 | 已实现且充分独立测试 | 已实现并有链接运行示例 |
| 输入 | `.ll` / `.bc` 文件 | 原生 `llvm::Module &` |
| LLVM 依赖 | 后端程序自带 | 宿主统一构建要使用 LLVM 18 |
| 可复现性 | 很容易保存失败 IR | 要主动导出 |
| 故障隔离 | 进程隔离 | LLVM fatal 可能影响整个驱动 |
| 首版选择 | **推荐** | 中端准备好后可切换 |

**无论哪种方案，后端库使用同一套代码生成逻辑**，不需要重写指令选择/寄存器分配。建议先用文件交接跑通 `main.ll → main.o → 可执行文件`，检查运行结果和多模块调用，再决定是否迁移内存接口。

默认使用静态重定位和 `-no-pie`；`--reloc-model pic` 已支持 PIC 对象和默认 PIE 链接，但仍不承诺共享库或其他目标平台；中端生成的合法 LLVM IR 也可能因为缺失 Nova 安全语义而得到错误结果。详见[测试报告](testing.zh-CN.md)。
