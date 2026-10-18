# LLVM 18 官方 CodeGen 测试样例

本目录中的 `llvm18/*.ll` 是从 LLVM 项目官方仓库 **`llvmorg-18.1.8`** 标签下的 `llvm/test/CodeGen/X86/` 取得的原始测试用例，未经语义修改。

- 原始仓库：https://github.com/llvm/llvm-project
- 固定版本：https://github.com/llvm/llvm-project/tree/llvmorg-18.1.8/llvm/test/CodeGen/X86
- 文件来源：`https://raw.githubusercontent.com/llvm/llvm-project/llvmorg-18.1.8/llvm/test/CodeGen/X86/<文件名>`
- 协议：见同目录的 `LLVM-LICENSE.txt`（Apache-2.0 WITH LLVM-exception）。

**测试范围与解释：**

- 用 `test_upstream_llvm18.py` 在离线环境中读取这些原始 `.ll`，对符合 x86-64 Linux 约束的 10 个样例分别生成 ELF `.o` 和汇编 `.s`，并覆盖不同代码生成优化级别。
- 另外两个样例分别声明了 32 位 macOS 和 32 位 Linux 目标三元组，预期后端明确拒绝；不把它们算成代码生成故障。
- 原始用例中的 `; RUN:` / `; CHECK:` 是 LLVM 上游 `lit + FileCheck` 的断言；本项目当前仅检验**代码生成成功、产物 ELF 属性、汇编输出以及目标平台拒绝规则**，尚未全面执行上游每个 `RUN` / `CHECK`，不应宣称“通过所有 LLVM 官方断言”。
- 多数上游 `.ll` 是编译器回归片段，**没有 `main`，不能直接链接执行**。为验证可执行语义，项目另外使用 `test_programs.py` 将多种独立 C 小程序生成 LLVM 18 IR，再经 Nova 后端编译、LLD 链接和执行验证；这不是 Nova 前中端语义验收。
- 保留文件原始内容，脚本校验固定 SHA256，方便复现。

手动运行（先完成 `cmake -S backend -B backend/build` 和构建）：

```bash
ctest --test-dir backend/build --output-on-failure -V
```
