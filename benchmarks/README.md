# 编译 benchmark

正式入口 `run.py` 测量真实 Nova 源码到实际 LLVM 18 后端汇编的完整链路，见 [端到端说明](../docs/benchmarks/end-to-end.md)。

分阶段定位使用 `components.py`，见 [组件基准说明](../docs/benchmarks/README.md)。

## 与 Clang/GCC 的编译性能对比

- `compile_scale.py`：按规模生成 Nova/C++ 等价内核，比较 NVC/Clang/GCC 的源码→IR、源码→目标文件时间、峰值 RSS，并调用 `nvc-middle-bench` 采集前端/lowering/逐 Pass 剖面。结果写入 `results.json`。
- `compile_workloads.py`：`compile_scale.py` 的工作负载生成器（Nova 与 C++ 同构）。
- `summarize_compile_scale.py`：把 `results.json` 渲染为 Markdown 表格。
- `compare_compilers.py`：同一组标量内核的运行期对比（NVC 目标文件 + 测试 Runtime vs Clang/GCC）。

报告与瓶颈分析见 [编译器对比基准](../docs/benchmarks/compiler-comparison.md)，优化实施与复测结果见 [编译性能优化报告](../docs/benchmarks/compiler-optimization.md)。这些脚本只测量，不修改编译器；NVC 的 Pass 级计时通过 `nvc-middle-bench` 的 `runTimed` 接口获得。
