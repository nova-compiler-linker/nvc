# 编译 benchmark

正式入口 `run.py` 测量真实 Nova 源码到实际 LLVM 18 后端汇编的完整链路，见 [NVC 编译性能说明](../docs/benchmarks/performance.md)。

分阶段定位使用 `components.py`；测量端点和图表见 [NVC 编译性能说明](../docs/benchmarks/performance.md)。

## 与 Clang/GCC 的编译性能对比

- `compile_scale.py`：按规模生成 Nova/C++ 等价内核，比较 NVC/Clang/GCC 的源码→IR、源码→目标文件时间、峰值 RSS，并调用 `nvc-middle-bench` 采集前端/lowering/逐 Pass 剖面。结果写入 `results.json`。
- `compile_workloads.py`：`compile_scale.py` 的工作负载生成器（Nova 与 C++ 同构）。
- `summarize_compile_scale.py`：把 `results.json` 渲染为 Markdown 表格。
- `compare_compilers.py`：同一组标量内核的运行期对比（NVC 目标文件 + 测试 Runtime vs Clang/GCC）。
- `feature_scale.py`：NVC-only 的数组/字符串/类/引用/match/async/生成器/多模块扩展基准；不伪造 Clang 对照。
- `runtime_features.py`：五个同步特性内核的最终可执行文件运行期对比（NVC 测试 Runtime vs Clang/GCC `-O2`）；`--opaque` 额外生成带 `noinline` 调用边界的 C++ 对照，避免固定循环被整段折叠。
- `runtime_suite.py`：18 个最终可执行文件内核（算术、嵌套循环、倒序循环、数组读写/迭代、字符串/切片、类/继承/虚调用、引用交换、match、分支、递归、调用链），每个内核检查 97 个输入并计时 20,000 次调用。
- `plot_performance.py`：从 `results.json` 生成性能文档 SVG 图表（需要 matplotlib，仅文档工具）。
- `plot_suite.py`：生成 18 内核运行期矩阵 SVG。
- `results/`：最后一轮优化的原始 JSON；`performance.md` 和 `figures/` 是最新报告与图表。

性能报告、瓶颈分析和复测结果统一见 [NVC 编译性能说明](../docs/benchmarks/performance.md)。这些脚本只测量，不修改编译器；NVC 的 Pass 级计时通过 `nvc-middle-bench` 的 `runTimed` 接口获得。
