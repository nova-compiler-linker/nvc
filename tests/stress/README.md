# Nova 编译器压力测试

本目录生成并运行大规模 Nova 源码语料，压测真实 `nvc` 前端、lowering、7 个固定 Pass、IR 校验、manifest 和抽样后端交付；不修改编译器，也不把“生成了 IR”当作语义正确性结论。

## 组成

- `generate_corpus.py`：确定性生成源码语料和 `manifest.json`。默认 3,700 例：
  3,000 个有效程序、500 个已知无效程序、200 个鲁棒性/截断输入。
- `run_stress.py`：并行编译语料，检查退出码、IR/manifest 非空、无信号/超时，并对抽样执行 `--verify-each`、无 Pass、重复编译确定性、LLVM 18 后端交付。
- 语料和报告写到 `build/`（忽略目录），不提交生成的数千个文件。

## 覆盖方向

有效程序覆盖：常量/变量算术、调用链、条件与循环、`range` 嵌套/正负步长/`break`/`continue`、固定数组与数组形参、字符串长度/索引/切片/比较、类/构造/继承/override/虚调用、引用绑定与返回引用、async/await、生成器与流迭代、`match` 值/条件模式、全局常量与 `math`、深层表达式、多函数模块、多文件模块。

无效程序覆盖：语法错误、未声明名字、类型不匹配、重复函数、字面量除零、零步长、循环外 `break`、返回类型错误、非 bool 条件、写 const 引用、数组形状不匹配、未初始化读取。

鲁棒性程序包括截断、删除分号/括号、注释结尾和畸形类成员；只要求不崩溃、不挂起，接受或拒绝都可以。

## 运行

```sh
python3 tests/stress/generate_corpus.py --output build/stress-corpus
python3 tests/stress/run_stress.py \
  --corpus build/stress-corpus \
  --compiler build/clang-release/nvc \
  --backend build/backend-llvm18/nova-llvm-backend \
  --bridge tools/backend_bridge.py \
  --jobs 8 --timeout 4
```

报告：`build/stress-report/summary.md` 和 `results.json`。`--limit N` 可只跑前 N 例；`--keep` 保留成功用例的工作目录。`--valid/--invalid/--robust` 可调整生成规模。

## 最近结果（2026-12-09）

- 默认 3,700 例，0 失败，8 并发，4.9 s（编译为主，不是性能基准）。
- 扩展到 10,000 个有效程序 + 1,000 个无效程序 + 300 个鲁棒性输入：**11,299 例，0 失败**，14.3 s；400 个后端目标文件抽样、1,000 个 `--verify-each`、500 个无 Pass、500 个双跑确定性样本全部通过。
- 3,000 个有效程序全部产出非空 IR + manifest；120 个后端目标文件抽样成功；300 个 `--verify-each`、150 个无 Pass、150 个双跑确定性样本通过。
- 有效方向：算术 400、调用链 300、控制流 300、range 300、数组 300、字符串 300、类 300、引用 200、async 150、match 150、全局/math 150、深层 100、多函数 25、多模块 25。
- 500 个已知无效程序全部被拒绝；200 个鲁棒性输入全部终止且无信号。

## 压测发现并修复的问题

畸形类成员 `class C { public static let k: int = 3; ... }` 曾使 `parseMemberGroup` 的错误恢复在 `;` 上反复调用 `parseMember` 而不消费 token，导致 `nvc` 挂起（不是崩溃）。修复位于 `src/Parse/Parser.cpp`：访问说明符后缺少 `{` 时同步到 `;`/`}`；类成员循环和访问组循环都加入“位置未前进则强制前进”的保护。回归在 `tests/test_parser.cpp` 的 `malformed_class_member_terminates`。

## 边界

这是编译期压力测试，不执行生成的程序；运行时语义由 `compare_compilers.py`、lowering 行为测试、常量/循环边界差分和后续 linker 全量测试分别覆盖。async/类/引用用例只使用当前前端已接受的子集；语料通过不代表规范所有条款已实现。后端只抽样 1/25，避免把 LLVM codegen 时间混入编译吞吐统计。
