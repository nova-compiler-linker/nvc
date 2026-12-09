# NVC 编译性能优化报告（2026-12-09）

本文记录在基线测量之后的优化实现与复测结果。基线的问题定位、逐 Pass 数据和公平性说明见 [编译器对比基准](compiler-comparison.md)；本文件只回答“改了什么、效果多少、还剩什么”。

测量环境与基线相同：Release、`x86_64-unknown-linux-gnu`、LLVM 18.1.8、Clang 21.1.8、GCC 15.2.0、WSL2/AMD Ryzen 7 8845H；编译器进程绑 CPU 2。最终原始数据在 `build/benchmark-compile-scale-final/results.json`，基线在 `build/benchmark-compile-scale-baseline/results.json`。

## 结果摘要

| 用例 | 优化前 NVC | 优化后 NVC | 提升 | 优化后 Clang -O2 | NVC/Clang |
|---|---:|---:|---:|---:|---:|
| branch_chain 1024 | 13,725.1 ms | 91.3 ms | 150.4x | 114.9 ms | **0.79x** |
| many_functions 1024 | 4,708.7 ms | 175.0 ms | 26.9x | 144.5 ms | **1.21x** |
| loops 128 | 38,068.1 ms | 69.7 ms | 546.5x | 116.5 ms | **0.60x** |

- `branch_chain` 和 `loops` 已快于 Clang -O2；`many_functions` 慢 21%，三个用例都已落在同一数量级，不再出现随规模爆炸的超线性退化。
- 规模趋势：`branch_chain` 128→512→1024 的 NVC 时间为 11.6→36.9→91.3 ms（接近线性到 2 次方）；`loops` 32→64→128 为 9.1→22.6→69.7 ms（此前是 225→2645→38,068 ms 的四次方）。
- 小输入 NVC 显著更快（进程启动和 IR 规模都小）：`branch_chain 8` 3.0 ms vs Clang 19.5 ms；`loops 8` 3.7 ms vs 21.4 ms。

完整逐规模对比：

| 工作负载 | 规模 | 优化前 NVC | 优化后 NVC | 提升 | Clang -O2 | 优化后/Clang |
|---|---:|---:|---:|---:|---:|---:|
| branch_chain | 8 | 7.3 | 3.0 | 2.5x | 19.5 | 0.15x |
| branch_chain | 32 | 20.9 | 5.8 | 3.6x | 23.3 | 0.25x |
| branch_chain | 128 | 123.6 | 11.6 | 10.7x | 23.9 | 0.48x |
| branch_chain | 512 | 2554.1 | 36.9 | 69.2x | 50.5 | 0.73x |
| branch_chain | 1024 | 13725.1 | 91.3 | 150.4x | 114.9 | 0.79x |
| many_functions | 32 | 31.0 | 6.6 | 4.7x | 22.9 | 0.29x |
| many_functions | 128 | 151.9 | 19.7 | 7.7x | 34.9 | 0.57x |
| many_functions | 512 | 1293.5 | 73.9 | 17.5x | 80.8 | 0.91x |
| many_functions | 1024 | 4708.7 | 175.0 | 26.9x | 144.5 | 1.21x |
| loops | 8 | 12.4 | 3.7 | 3.3x | 21.4 | 0.17x |
| loops | 16 | 34.9 | 5.3 | 6.6x | 24.5 | 0.22x |
| loops | 32 | 225.0 | 9.1 | 24.8x | 31.7 | 0.29x |
| loops | 64 | 2645.5 | 22.6 | 117.0x | 49.7 | 0.46x |
| loops | 128 | 38068.1 | 69.7 | 546.5x | 116.5 | 0.60x |

## 实施的改动

### 1. 支配关系：从 O(B³) 位矩阵到近线性 idom + 欧拉序

- `lib/middle/Dominators.cpp`：用 Cooper-Harvey-Kennedy 迭代求直接支配者；在支配树上做欧拉序，`dominates(a,b)` 变成区间包含判断 O(1)；支配边界按 idom 链计算。
- `lib/ir/Verifier.cpp`：校验器不再构造 `vector<vector<bool>>` 的 B² 支配矩阵，改为同一套 idom + pre/post 区间。`NotDominated` 检查仍保留，不可达块语义与旧实现一致。
- 同时消除了旧实现里“求 idom 时对每个块扫描所有候选并 `std::count` 支配集合”的第二层 O(B³)。

这是 `branch_chain` 最大的单项改进：`mem2reg` 在 1024 分支上的前置支配树成本从 10.56 s 降到毫秒级；校验从每次约 168 ms 降到约 30 ms。

### 2. `simplifycfg` 批量合并

`lib/middle/CFGOptimization.cpp` 原先每轮只合并一个基本块（`break`），每合并一次重建两次支配树；在 `loops` 128 上形成四次方。现在每轮从一次 CFG 快照收集所有“单前驱且前驱以 `br` 指向它”的候选，逐个合并时只做局部重验证，每轮结束再重建一次支配树。

`loops` 128 的 `simplifycfg` 本体从 37.27 s 降到约 4 ms；完整编译从 38.1 s 降到 69.7 ms。

### 3. `mem2reg` 不再为空转付费

`lib/middle/Mem2Reg.cpp`：先收集 entry 的 alloca；没有候选就不构建支配树。支配树本身已改为近线性，因此 `branch_chain` 1024 的 `mem2reg` 从 10.56 s 降到约 9 ms，并从原来的“0 个提升”变为真正提升标量槽。

### 4. lowering：标量槽不再被 `region_bind` 强制逃逸

- `lib/lowering/Lowering.cpp`：`local()` 和参数 setup 只在槽类型是 pointer/aggregate，或该声明确实出现在 `Category::Borrow` 的借用事实/`BindReferenceExpr` 的根时，才调用 `region_bind`。新增 `borrowed_slots_` 预扫描，来源是 `unit_.borrows` 中与借用表达式关联的 `root_declaration`，以及 `BindReferenceExpr` 的 `DeclRef`。
- `lib/lowering/Managed.inc` 的 `rootValue`：新增 `stackAddress()`，对 `alloca` 及其 GEP/pointer-offset 派生地址不再登记 GC 根。栈地址不是托管对象；真正含指针的槽仍由 `initializeRootSlot` 登记。
- 结果：`branch_chain` 1024 的 IR 从 4.19 MB/43,025 指令降到 1.99 MB/18,439 指令；`many_functions` 1024 从 9.93 MB/101,393 指令降到 4.88 MB/41,991 指令；标量槽可以被 `mem2reg` 提升（`many_functions` 1024 提升 1026 个 alloca）。

### 5. trap 消息不再为每个检查分配字符串槽

`lib/lowering/Lowering.cpp` 新增 `stringGlobal()` 缓存：文件路径和错误消息变成内部 `{ptr,i64}` 字符串全局，`trap()` 直接用 `load` 读取消息、把文件全局地址传给 `__nova_trap`。原先每个溢出检查在入口块分配字符串槽并构造 `{ptr,i64}`；`branch_chain` 1024 的 3,072 个这类 alloca 和对应 store 被消除，IR 进一步减半，且 trap 语义、错误码、源位置和 `flush stdout` 行为不变。

### 6. 校验次数与数据结构的收敛

- `PassManager` 默认不再每个 Pass 后全量校验；新增 `--verify-each` 调试选项。最终交付校验仍在 `emitBackendIR` 中执行。
- `verify` Pass 内部校验后不再重复一次通用后置校验。
- `emitBackendIR` 在管线尾部已经校验时（`PipelineResult::output_verified`），打印前跳过重复校验；`ir::print` 新增 `verify_first=false`，只供已校验的调用方使用。
- `emitBackendManifest` 直接对已渲染的 IR 文本计算 FNV 指纹，不再重新打印/校验整个模块。
- `lib/ir/Verifier.cpp`：用哈希集合替代 `std::set`，用“收集-排序-比较”的 O(N log N) 反向边检查替代逐操作数 `std::count`（后者在共享 runtime 根 token 上是 O(U²)）；预分配容器。
- 一次完整源→IR 的完整校验从 13 次降到 2 次（`verify` Pass + 最终交付；无 Pass 时只有最终交付）。

### 7. GVN：DFS + 撤销日志

`lib/middle/GVN.cpp`：不再为每个支配树子节点深拷贝 `std::map<vector<size_t>, Value*>` 值表；改为沿支配树 DFS，用一个共享表加“本块插入键”的撤销日志。`branch_chain` 1024 的 GVN 从 141 ms 降到约 5–11 ms；`many_functions` 1024 从 184 ms 降到约 9–23 ms。

### 8. 打印器与符号表

- `lib/ir/Printer.cpp`：每个函数只构造一次 `FunctionPrinter`（原实现对每个参数都重建一次）；名字表/保留名集合改用 `unordered_map`/`unordered_set`。
- `include/nvc/ir/IR.h`、`lib/ir/IR.cpp`：Module 增加跨函数/全局/数据共享的 `symbols_` 哈希表，`addFunction`/`addGlobal`/`addExternalGlobal`/`addData` 的重复名检查从 O(N) 扫描降到 O(1)（仅在冲突时扫描以保留具体错误信息）；`eraseFunctions`/`eraseGlobals` 同步删除符号。
- `lib/lowering/Lowering.cpp`：`runtime()` 增加符号缓存，避免每次 trap/运行时调用都线性扫描整个模块的函数表。`many_functions` 1024 的 lowering 从约 192 ms 降到约 30 ms（不含 final verify）。

## 验证

- `middle.contract`、`middle.ir`、`middle.passes`、`middle.optimizations`、`middle.lowering`、`middle.lower-demo`、`middle.pipeline-demo`、`compiler.interface` 全部通过。
- `nvc-pass-tests` 的 24 个差分 CFG/576 个输入、`nvc-optimization-tests` 的 46 个用例通过，覆盖支配树、phi、循环、DCE、内存优化等行为。
- `benchmarks/compare_compilers.py` 重跑通过：三个内核的 NVC/Clang/GCC checksum 全部一致，说明新的 trap 字符串全局、标量槽处理和根/区域改动没有改变可观察结果。运行时间仍受测试 Runtime 记账影响（见下）。
- `middle.delivery` 仍因本机 Clang 21 找不到 GCC 16 的 C++ 头文件而无法运行；这与本轮改动无关，构建使用 `--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/15` 绕过。

## 仍存在的差距

1. **`many_functions` 1024 仍慢 21%**：1025 个极小函数，每个仍带 `roots_enter`/`region_enter`/`region_leave`/`roots_leave` 以及一个参数 alloca（`mem2reg` 后已消除 alloca）。下一步是按函数做 managed/borrow 使用分析，纯标量函数完全跳过 roots/region；这也会改善运行期，每调用少一次 `malloc/free` 和两个 region 对象。
2. **源→目标文件仍慢**：`branch_chain` 1024 的 NVC 目标文件 633 ms vs Clang 190 ms，`many_functions` 1024 为 1,594 ms vs 390 ms。原因不是前端/中端，而是 Python 清单桥 + 独立 LLVM 18 后端处理尚未充分优化的 IR；后端 `--opt 2` 在 18k 指令/5k 块上花的时间远大于 Clang 对 68 条优化后 IR 的 codegen。若要继续缩短，应优先减少 IR 规模（trap 冷路径、函数级 roots/region），再将桥接改为原生 exec。
3. **生成代码运行期仍慢**：`range_sum` 1.72 µs/次、`branch_chain` 0.94 µs/次、`call_chain` 2.69 µs/次（测试 Runtime；Clang 为 1.6–27 ns）。测试 Runtime 的 `region_enter`/`roots_enter` 分别做 `make_unique`/`malloc`，且全局容器随调用累积，放大了差距；但每个函数/块的 region/root 调用序列仍需按第 1 条收敛。
4. **`loops` 的 `mem2reg` 仍占 50 ms**：128 个可提升槽、每槽两轮全块数据流。支配树已快，剩余是逐槽 worklist 的常数；若继续优化，可把所有槽的定义性/活跃性合并到一次数据流。

## 复现

```sh
cmake --preset clang-release
cmake --build --preset clang-release --parallel
cmake -S backend -B build/backend-llvm18 -DCMAKE_BUILD_TYPE=Release \
  -DLLVM_CONFIG_EXECUTABLE=/usr/bin/llvm-config-18
cmake --build build/backend-llvm18 --parallel

python3 benchmarks/compile_scale.py \
  --compiler build/clang-release/nvc \
  --backend build/backend-llvm18/nova-llvm-backend \
  --output build/benchmark-compile-scale-final \
  --cpu 2
python3 benchmarks/summarize_compile_scale.py \
  build/benchmark-compile-scale-final/results.json \
  --markdown build/benchmark-compile-scale-final/summary.md
```

调试时可用 `--verify-each`（CLI 和 `nvc-middle-bench` 都支持）恢复“每个 Pass 后全量校验”，用于定位 Pass 产生的非法 IR；生产交付仍由 `emitBackendIR` 做最终校验。

原始数据：

- `build/benchmark-compile-scale-baseline/results.json`：优化前。
- `build/benchmark-compile-scale-final/results.json`：优化后。
- `build/benchmark-runtime-comparison-optimized/results.json`：优化后的运行期/目标文件对比。
- 每个用例目录保留 `.nova`、`.cpp`、IR、目标文件和剖析产物。

## 边界

本轮优化没有改变 Nova 语言语义、Runtime ABI 版本或后端目标配置；trap 仍走 `__nova_trap`，根/区域调用仍是 `nova-runtime-v1` 接口。比较仍是三个合成内核的源码→IR 延迟，不代表完整应用或所有 Nova 特性的编译性能；源→目标文件、生成代码运行期和完整应用负载应分别验收。
