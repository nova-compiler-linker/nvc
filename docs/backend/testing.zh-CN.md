# Nova 后端 LLVM IR 测试报告（M0 扩展 / v0.2）

> 测试目标：脱离 Nova 前、中端，直接检验已经 Lowering 的 LLVM IR 是否能够被当前后端处理。测试环境：LLVM 18、Clang 18、LLD、x86-64 Linux。

## 1. 官方 LLVM 18 测试语料

从 [LLVM 官方仓库 llvmorg-18.1.8](https://github.com/llvm/llvm-project/tree/llvmorg-18.1.8/llvm/test/CodeGen/X86) 取回并保存了 **12 份未经修改的原始 `.ll` 文件**，详见 [来源、许可及使用限制](../../backend/tests/upstream/README.md)。

| 官方测试文件 | 主要涉及场景 | 本后端预期 |
|---|---|---|
| `2004-03-30-Select-Max.ll` | 条件选择 | 成功 |
| `2006-10-19-SwitchUnnecessaryBranching.ll` | switch / 分支 | 成功 |
| `2007-03-15-GEP-Idx-Sink.ll` | GEP、指针地址计算 | 成功 |
| `2020_12_02_decrementing_loop.ll` | 循环、控制流 | 成功 |
| `SwitchLowering.ll` | switch Lowering | 成功 |
| `add-i64.ll` | 64 位整数加法 | 成功 |
| `add-sub-nsw-nuw.ll` | 整数加减及 nsw/nuw 标记 | 成功 |
| `and-with-overflow.ll` | 位运算与溢出相关处理 | 成功 |
| `atomic-add.ll` | 原子读改写 | 成功 |
| `atomic-load-store.ll` | 原子读写 | 成功 |
| `2008-12-01-loop-iv-used-outside-loop.ll` | 32 位 macOS 目标 | **预期拒绝** |
| `2009-02-04-sext-i64-gep.ll` | 32 位 Linux 目标 | **预期拒绝** |

对于上述 10 份适用目标平台的 IR，测试脚本会逐份核对 SHA256，并分别在机器码生成优化级别 `--opt 0/1/2/3` 下生成 `.o`，检查 ELF64、`ET_REL` 和 `EM_X86_64` 字段，再生成一份非空汇编 `.s`。另外 2 份检查不匹配的 Target Triple 产生明确报错且不生成输出。

**限制：** 这是对官方 IR 的生成与格式兼容性测试，**没有执行原测试文件里的所有 `FileCheck` 指令断言**。这些上游用例通常没有 `main`，不能直接运行。也不代表支持任意 LLVM 版本、CPU 扩展或平台。

## 2. 可执行语义测试

使用 `clang-18 -target x86_64-unknown-linux-gnu` 将 **15 类自检 C 程序**分别在 `-O0`、`-O2` 下生成真实 LLVM IR；交由 `nova-llvm-backend` 生成目标文件、Clang + LLD 链接，实际运行程序并检查退出码 **必须为 0**。

| 类别 | 验证点 |
|---|---|
| 分支和条件选择 | `if`、条件表达式及可能的 `phi` |
| 循环 | 求和和循环退出 |
| 递归 | Fibonacci 函数调用 |
| 浮点 | `double` 乘加 |
| 栈和数组 | `alloca` / `load` / `store` / 下标 |
| 结构体字段 | 结构体对齐与 `getelementptr` |
| `switch` | 多分支选择 |
| 全局变量/字符串 | 全局数据、只读字符 |
| 间接函数调用 | 函数指针 |
| 溢出检查 | `__builtin_add_overflow` |
| 内存复制 | `__builtin_memcpy` |
| 64 位算术 | long 乘法、除法 |
| 向量 | SSE 宽度的 4×i32 向量 |
| 原子读改写 | `__atomic_fetch_add` |
| 七参数调用 | x86-64 调用约定中的寄存器和栈传参 |

这 **30 次链接执行全部通过**。测试检查最终程序的运算结果，而不仅仅是目标文件能否生成。它们主要验证 LLVM 后端与标准 C ABI 的组合，**不代替 Nova 自身的语义及自定义 ABI 验证**。

## 3. 后端重构后的新增回归

- 原有冒烟测试从 **11 项扩展到 18 项**：新增无效输入保留原有目标文件、DataLayout 不匹配后保留旧产物、成功后替换产物、硬链接/软链接输入输出别名拒绝、目标目录不存在、错误优化等级等。
- **LLVM 官方 llc-18 差分测试**：对前述 10 份 x86-64 LLVM 官方 IR 分别使用 `--opt 0` 和 `--opt 2`，独立调用 Nova 后端和 `llc-18`，共进行 **20 组比对**；检查 ELF64/x86-64、ET_REL 属性及对外导出的已定义符号集合一致。
- **真正的 C++ 内存接口测试**：通过 [examples/inprocess.cpp](../../backend/examples/inprocess.cpp) 中的 `llvm::IRBuilder` 构建 `llvm::Module`，直接链接并调用 `nova_backend_codegen` 静态库生成 `.o`，使用 Clang + LLD 链接可执行文件，检查退出码 42。此测试不经过后端 CLI，也不把 IR 先输出成 `.ll`。

差分测试**不是**逐字节比较目标文件，也没有运行上游的所有 `lit/FileCheck` 指令级断言，更不是 Nova 语言语义证明；对 `llc-18` 的比较仅涵盖对象格式和导出符号。

## 4. 运行方法

从仓库根目录运行，测试本身不依赖网络：

```bash
cmake -S backend -B backend/build -DCMAKE_BUILD_TYPE=Release
cmake --build backend/build --parallel 2
ctest --test-dir backend/build --output-on-failure -V
```

也可单独运行：

```bash
python3 backend/tests/test_upstream_llvm18.py backend/build/nova-llvm-backend
python3 backend/tests/test_programs.py backend/build/nova-llvm-backend
```

## 5. 还未完成的验证

- 正式 Nova 中端真实输出的多类型 IR 与 ABI 联调。
- Nova 对象、引用、数组、字符串的实际布局及运行时行为。
- GC 根发现和异步、生成器完整 Lowering 后的 IR。
- 与正式 `nvld` 的 ELF 对接。
- 上游 `lit/FileCheck` 的全部特定 CPU 和指令级断言。

**结论：** 对于当前“LLVM IR → x86-64 ELF 目标文件”的职责，测试覆盖已由最初 11 个冒烟测试扩展为官方 LLVM 回归语料与 30 次真实程序执行验证；它证明代码生成基本通路的可靠性，但不是 Nova 全语言完备性证明。
