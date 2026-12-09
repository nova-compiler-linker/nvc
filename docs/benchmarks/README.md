# 编译组件基准与用例迁移

正式的 Nova 源码到实际 LLVM 18 后端汇编测量见 [端到端 benchmark](end-to-end.md)。
与 Clang/GCC 的编译时间、规模退化和逐 Pass 瓶颈分析见
[编译器对比基准](compiler-comparison.md)；优化实施与复测结果见
[编译性能优化报告](compiler-optimization.md)。
大规模源码语料与编译器压力测试见 [压力测试说明](../../tests/stress/README.md)。
NVC→LLVM 18→NVLD 的真实端到端生成/执行测试见 [端到端测试说明](../../tests/e2e/README.md)。

本文保留手工 AST/宿主兼容测试，用于分阶段定位成本。

基准支持两种输入：默认手工构建 Typed AST；`--source` 生成并读取真实 Nova 源码，经前端产生 Typed AST。使用独立参考结果检查优化前后行为，再测量；不把生成器“生成了 IR”当性能或正确性结论。

```sh
cmake --preset clang-release
cmake --build --preset clang-release --parallel
python3 benchmarks/components.py --driver build/clang-release/nvc-middle-bench \
  --clang /path/to/clang++ --llvm-as /path/to/llvm-as \
  --output build/benchmark --iterations 7 --size 32 --calls 10000
```

真实源码模式：

```sh
python3 benchmarks/components.py --source --driver build/clang-release/nvc-middle-bench \
  --clang /path/to/clang++ --llvm-as /path/to/llvm-as \
  --output build/benchmark-nova-source --iterations 7 --size 32 --calls 10000
```

源码模式在输出目录保存 `.nova`，驱动的 `--source FILE` 也可直接读取已有源码。
两种模式分别报告，不把输入结构和 Runtime 开销不同的结果解释为版本性能差。

输出 `results.json`、每个用例的优化前/后 `.ll` 和后端清单。三个确定性内核为 range_sum（检查循环和累加）、branch_chain（分支序列）、call_chain（多级内部调用）。所有执行输入逐项覆盖0..96，独立 C++ 公式核对结果；测量循环另检查累计 checksum。参数限制避免溢出，trap 路径另由 lowering 的行为测试覆盖。

驱动固定采用 `mem2reg, instcombine, simplifycfg, sccp, gvn, dce, verify`；这是可重现实验配置，不是 Nova 的正式优化等级。计时分为 frontend（源码模式，含文件读取/语义分析/Contract 生成）、lower（含 AST 验证与构建）、优化（不含管线构造）、交付序列化（含最终验证），使用单调时钟，默认预热2轮、取7轮中位数。手工 AST 构建不计入 lowering 时间；源码模式的前端时间单列。Release/Debug、Clang 版本、宿主、目标、Pass 列表、IR 文本字节数/指令数均保留，比较时使用相同环境、输入和配置。

执行测量先用官方 llvm-as 校验，再交叉生成 x86-64 ELF，随后使用独立宿主目标副本、Clang `-O0` 生成本机可执行文件。每个样本在进程内多次调用，不把进程启动耗时算作单次执行耗时。参考公式仅作正确性 oracle，不把其与 Nova 的耗时比值包装成性能结论。RuntimeFixture 仅提供未触发 trap 的符号链接；手工 AST 的三个标量内核不使用 GC/异步。真实前端输出含借用/根记录，当前会触发测试 Runtime 的区域与根操作；其耗时不代表生产 GC、分配或调度性能。

## 能否借用 LLVM 测试

可以借鉴成熟用例的测试意图，并保留原始 .ll 做 IR/后端回归；不能把 `.ll → Nova` 作为可靠的反编译，更不能只运行改写后的程序就认定等价。

| 上游资料 | 用途 | 迁移处理 |
|---|---|---|
| llvm/test/CodeGen/ARM | ARM 指令生成、目标特定回归 | 不适合直接充当当前 x86-64 中端性能集；含 intrinsic、目标特定 ABI、undef/poison、nsw 等需单独审查 |
| llvm/test/CodeGen/X86 | 当前目标的机器代码回归 | 由后端保留 .ll 与 FileCheck 意图；不强求存在等价 Nova 源码 |
| llvm/test/Transforms | 单个优化的 IR 输入/期望 | 按本项目支持子集改写独立 IR 回归，核对变换前后的可观察行为 |
| llvm-test-suite/SingleSource 等 | 整程序与性能、参考输出 | 前中端适配完成后优先逐例移植算法到 Nova，独立输入/输出 oracle，再加入计时 |

`backend/` 已有带 LLVM 许可与来源说明的 LLVM 18 .ll 集，可先运行其现成测试，无需重复搬运。若新增上游文件，锁定 tag/commit、原路径、许可证、测试意图、支持的输入域、排除的 UB/目标特性、Nova 语义差异与参考输出；保留必要版权与来源，不伪称原作。文本翻译或自动辅助改写不能代替上述审查。

三个内核已增加真实 `.nova` 输入，经前端生成 AST，复用独立 C++ oracle。C/C++ 原程序、原 .ll 和 Nova 程序分别执行进行差分；明确整数检查/溢出、字节字符、数组句柄及浮点的语义差异。正确性通过后才录入性能报告。添加数组/对象/async 性能项前先连接生产 Runtime，否则主要测到的是测试替身。

参考：[LLVM Testing Guide](https://llvm.org/docs/TestingGuide.html)、[LLVM Test Suite Guide](https://llvm.org/docs/TestSuiteGuide.html)。前者区分小型回归与整程序测试，后者提供参考输出及运行/编译时间、代码大小等度量的方法。

## 结果与复现信息

`results.json` 包含 Git 提交、工作区是否有未提交修改、驱动和 RuntimeFixture 的 SHA-256、
生成源码 SHA-256、编译器与宿主、显式目标、Pass 列表、原始采样、IR 体积和执行 checksum。
执行时间为独立宿主副本、Clang `-O0`、测试 Runtime 下的数值；当前不是 LLVM 18 后端/生产 Runtime 性能。
参考验证覆盖每个整数输入 0..96；优化前后各预热一次宿主程序再采样，编译阶段预热两轮。

本机运行的原始结果放在忽略目录：`build/benchmark-merge-baseline/results.json`
（适配前手工 AST 基线）与 `build/benchmark-nova-source/results.json`（真实源码模式）。
这些是单机测量，不能作为跨平台性能结论或两个输入模式之间的优化提速结论。

早期分阶段/宿主兼容测量摘要见 [组件基准结果](source-results.md)，正式完整链路结果见 [LLVM 18 端到端实测](end-to-end-results.md)。
