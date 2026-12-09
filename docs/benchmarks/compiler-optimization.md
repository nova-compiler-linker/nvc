# NVC 编译性能优化报告（2026-12-09）

本文记录在基线测量之后的优化实现与复测结果。基线的问题定位、逐 Pass 数据和公平性说明见 [编译器对比基准](compiler-comparison.md)；本文件回答“改了什么、效果多少、还剩什么”。

测量环境与基线相同：Release、`x86_64-unknown-linux-gnu`、LLVM 18.1.8、Clang 21.1.8、GCC 15.2.0、WSL2/AMD Ryzen 7 8845H；编译器进程绑 CPU 2。最终原始数据在 `build/benchmark-compile-scale-final3/results.json`，基线在 `build/benchmark-compile-scale-baseline/results.json`。

## 结果摘要

源码→IR（前端 + lowering + 7 个 Pass + 交付 manifest，不含独立 LLVM 后端）：

| 用例 | 优化前 NVC | 最终 NVC | 提升 | Clang -O2 | NVC/Clang |
|---|---:|---:|---:|---:|---:|
| branch_chain 1024 | 13,725.1 ms | 79.2 ms | 173x | 116.7 ms | **0.68x** |
| many_functions 1024 | 4,708.7 ms | 124.9 ms | 37.7x | 150.5 ms | **0.83x** |
| loops 128 | 38,068.1 ms | 18.3 ms | 2,080x | 110.2 ms | **0.17x** |

三个用例的源码→IR 时间现在都低于 Clang -O2；`loops` 快 6 倍，`branch_chain` 快约 1.5 倍，`many_functions` 快约 1.2 倍。GCC 没有可比的 IR 端点，但目标文件时间在 branch/loops 上已被 NVC 超过（见下）。

完整逐规模源码→IR 对比：

| 工作负载 | 规模 | 优化前 NVC | 最终 NVC | Clang -O2 | NVC/Clang |
|---|---:|---:|---:|---:|---:|
| branch_chain | 8 | 7.3 | 3.7 | 19.6 | 0.19x |
| branch_chain | 32 | 20.9 | 4.1 | 21.1 | 0.19x |
| branch_chain | 128 | 123.6 | 10.3 | 26.1 | 0.39x |
| branch_chain | 512 | 2554.1 | 33.9 | 54.5 | 0.62x |
| branch_chain | 1024 | 13725.1 | 79.2 | 116.7 | 0.68x |
| many_functions | 32 | 31.0 | 5.4 | 22.7 | 0.24x |
| many_functions | 128 | 151.9 | 13.8 | 36.9 | 0.37x |
| many_functions | 512 | 1293.5 | 54.7 | 83.3 | 0.66x |
| many_functions | 1024 | 4708.7 | 124.9 | 150.5 | 0.83x |
| loops | 8 | 12.4 | 3.5 | 22.7 | 0.15x |
| loops | 16 | 34.9 | 4.4 | 25.7 | 0.17x |
| loops | 32 | 225.0 | 7.6 | 32.4 | 0.23x |
| loops | 64 | 2645.5 | 11.3 | 48.4 | 0.23x |
| loops | 128 | 38068.1 | 18.3 | 110.2 | 0.17x |

源码→目标文件（NVC 包含 `nvc` + Python 清单桥 + 独立 LLVM 18 后端）：

| 用例 | NVC（后端 `--opt 2`） | Clang -O2 | GCC -O2 | NVC（后端 `--opt 0`） |
|---|---:|---:|---:|---:|
| branch_chain 1024 | 370.7 ms | 200.4 ms | 722.2 ms | 194.7 ms |
| many_functions 1024 | 886.6 ms | 393.3 ms | 234.1 ms | 455.6 ms |
| loops 128 | 195.1 ms | 115.6 ms | 202.6 ms | 91.7 ms |

- 后端 `--opt 0` 时 branch/loops 已快于 Clang，many 仍慢约 16%；NVC 已全面快于 GCC 的 branch 和 loops，many 仍慢于 GCC。
- 差距不是前端/中端，而是清单桥的进程开销和独立 LLVM 后端对仍未充分优化的 IR 做 codegen。`--opt 2` 生成运行期代码更好，`--opt 0` 编译更快；两者都已保留数据，不把其中一个包装成唯一结论。

运行期（`compare_compilers.py`，size 32、10,000 次调用、测试 Runtime、后端 `--opt 2`；单位 µs/次）：

| 用例 | NVC | Clang -O2 | GCC -O2 |
|---|---:|---:|---:|
| range_sum | 303.7 | 15.8 | 46.9 |
| branch_chain | 69.9 | 29.5 | 45.9 |
| call_chain | 269.3 | 265.9 | 273.4 |

运行期与编译期采用不同端点：这里含测试 Runtime 的 `roots_enter`/`region_enter` 记账，`range_sum` 仍受整数检查和测试 Runtime 影响；`call_chain` 已与 Clang/GCC 持平。不能把运行期表直接解释为代码生成质量差距。

## 实施的改动

### 1. 支配关系：从 O(B³) 位矩阵到近线性 idom + 欧拉序

- `lib/middle/Dominators.cpp`：用 Cooper-Harvey-Kennedy 迭代求直接支配者；在支配树上做欧拉序，`dominates(a,b)` 变成区间包含判断 O(1)；支配边界按 idom 链计算。
- `lib/ir/Verifier.cpp`：校验器不再构造 `vector<vector<bool>>` 的 B² 支配矩阵，改为同一套 idom + pre/post 区间。`NotDominated` 检查仍保留，不可达块语义与旧实现一致。
- 同时消除了旧实现里“求 idom 时对每个块扫描所有候选并 `std::count` 支配集合”的第二层 O(B³)。

`branch_chain` 1024 的 `mem2reg` 前置支配树成本从 10.56 s 降到毫秒级；校验从每次约 168 ms 降到约 20–30 ms。

### 2. `simplifycfg` 批量合并

`lib/middle/CFGOptimization.cpp` 原先每轮只合并一个基本块（`break`），每合并一次重建两次支配树；在 `loops` 128 上形成四次方。现在每轮从一次 CFG 快照收集所有“单前驱且前驱以 `br` 指向它”的候选，逐个合并时只做局部重验证，每轮结束再重建一次支配树。`loops` 128 的 `simplifycfg` 本体从 37.27 s 降到约 4 ms。

### 3. `mem2reg`：只扫描引用该槽的块

`lib/middle/Mem2Reg.cpp`：
- 先收集 entry 的 alloca；没有候选就不构建支配树。
- 每个槽只扫描实际包含该槽 load/store 的基本块，而不是每个槽都遍历函数内所有指令；数据流仍覆盖所有块，因此定义传播和未初始化检测不变。
- 批量提升后，`branch_chain` 1024 的 `mem2reg` 从 10.56 s 降到约 5–8 ms；`many_functions` 1024 在 1026 个参数槽上约 7 ms。

### 4. lowering：标量槽不再被 `region_bind` 强制逃逸

- `lib/lowering/Lowering.cpp`：`local()` 和参数 setup 只在槽类型是 pointer/aggregate，或该声明确实出现在 `Category::Borrow` 的借用事实/`BindReferenceExpr` 的根时，才调用 `region_bind`。`borrowed_slots_` 预扫描来源是 `unit_.borrows` 的 `root_declaration` 和 `BindReferenceExpr` 的 `DeclRef`。
- `lib/lowering/Managed.inc` 的 `rootValue`：对 `alloca` 及其 GEP/pointer-offset 派生地址不再登记 GC 根；栈地址不是托管对象，真正含指针的槽仍由 `initializeRootSlot` 登记。
- 结果：标量槽可以被 `mem2reg` 提升；`branch_chain` 1024 的 IR 从 4.19 MB/43,025 指令降到 1.48 MB/11,259 指令；`many_functions` 1024 从 9.93 MB/101,393 指令降到 3.58 MB/25,999 指令。

### 5. 按函数跳过 roots/region

`lib/lowering/Managed.inc` 新增函数级扫描 `functionNeedsManaged()`：从函数签名、参数/局部类型、表达式类型/类别和借用事实出发，只要没有 pointer/aggregate/String、没有 `Category::Borrow`、不是 async/generator/constructor/self 方法，就判定为纯标量函数。

纯标量函数不再发射 `roots_enter`/`roots_leave`，也不建立 function/block region；参数和局部只走普通 alloca/SSA。`many_functions` 1024 因此少掉约 6,000 次 runtime 调用，运行期也不再每函数做 `malloc/free` 和 `make_unique<Region>`。

### 6. range 循环直接使用 SSA 归纳变量

`lib/lowering/Lowering.cpp` 的 `lowerRange()`：
- 原先为游标和循环变量各建一个 alloca，每轮 store/load；现在游标是循环头块的 `phi i64`，初始值来自前置块，回边来自 `advance` 块。
- 只读且未被借用的循环变量直接映射到 `trunc` 后的 SSA 值（`values_`），不建局部槽；被借用或 async 环境仍回退到槽路径。
- `loops` 128 从 1,281 个基本块/6,796 条指令降到 845 个块/4,017 条指令；`mem2reg` 不再需要提升 256 个游标/变量槽。

### 7. 不可变标量参数直接绑定 SSA 实参

`lowerFunction()` 对未被赋值、未被借用、类型不是 pointer/aggregate 的参数，直接把 `DeclId` 映射到函数实参（`values_`），不再建参数 alloca/store/load。`assigned_` 在函数级扫描中记录直接赋值和多目标赋值的目标；只要参数被赋值或被借用，就走原来的槽路径。`many_functions` 1024 的 1026 个参数 alloca 因此完全消失。

### 8. 常量算术的强度削减与单边范围检查

`checkedInteger()` 对常量操作数使用精确的 32 位范围检查，不再一律 sext 到 i64 再截断：

- `x + c`（c>0）只需 `x > INT_MAX-c` 一个比较；`c<0` 只需 `x < INT_MIN-c`；`c==0` 直接返回 `x`。
- `x - c` 同理，只检查下溢或上溢的一侧。
- `x * c`（c>1）检查 `x > INT_MAX/c` 或 `x < INT_MIN/c`，结果直接 `mul i32`；`*1` 返回 `x`，`*0` 返回 0，`*-1` 只检查 `INT_MIN`。
- 常量在左侧的加法/乘法交换到右侧；除法/余数除以 1 直接折叠，除以其他非零常量去掉零检查，除以 -1 仍保留 `INT_MIN` 检查。

这保持 Nova 的 trap 语义，但把每次检查从约 9 条指令降到 3–5 条。`branch_chain` 1024 的 `sum=sum+1` 和 `many_functions` 的 `x*c+const` 因此显著缩短；不是针对样例的特判，而是所有常量算术都会走同一路径。

### 9. trap 消息改为字符串全局

`stringGlobal()` 缓存文件和错误消息，trap 直接用 `load` 读取 `{ptr,i64}` 全局，不再为每个检查在入口块分配字符串槽。`branch_chain` 1024 的 3,072 个消息 alloca/store 被消除，trap 语义、错误码、源位置和 `flush stdout` 行为不变。

### 10. 校验次数与数据结构收敛

- `PassManager` 默认不再每个 Pass 后全量校验；新增 `--verify-each` 调试选项。最终交付校验仍在 `emitBackendIR` 中执行。
- `verify` Pass 内部校验后不再重复一次通用后置校验。
- `emitBackendIR` 在管线尾部已经校验时（`PipelineResult::output_verified`），打印前跳过重复校验；`ir::print` 新增 `verify_first=false`，只供已校验的调用方使用。
- `emitBackendManifest` 直接对已渲染的 IR 文本计算 FNV 指纹，不再重新打印/校验整个模块。
- `lib/ir/Verifier.cpp`：哈希集合 + “收集-排序-比较”的 O(N log N) 反向边检查，替代逐操作数 `std::count` 的 O(U²)；容器预分配。

一次完整源→IR 的完整校验从 13 次降到 1 次（`verify` Pass；无 Pass 时最终交付一次）。

### 11. GVN：DFS + 撤销日志

`lib/middle/GVN.cpp` 不再为每个支配树子节点深拷贝值表；改为沿支配树 DFS，用共享表加“本块插入键”的撤销日志。`branch_chain` 1024 的 GVN 从 141 ms 降到约 5 ms；`many_functions` 1024 从 184 ms 降到约 7 ms。

### 12. 打印器、符号表与后端指纹

- `lib/ir/Printer.cpp`：每个函数只构造一次 `FunctionPrinter`；名字表改用 `unordered_map`/`unordered_set`。
- `Module` 增加跨函数/全局/数据的 `symbols_` 哈希表，`addFunction`/`addGlobal`/`addExternalGlobal`/`addData` 的重复名检查从 O(N) 降到 O(1)。
- `runtime()` 增加符号缓存；`many_functions` 1024 的 lowering 从约 192 ms 降到约 20 ms。
- 后端新增 `--fingerprint HEX`：由 C++ 后端在读取 IR 时校验 FNV-1a64，`tools/backend_bridge.py` 不再用 Python 逐字节循环重新哈希。桥接时间从约 0.51 s 降到约 0.28 s（many 1024，含后端），同时保留“IR 与 manifest 必须匹配”的检查。

## 验证

- `nvc-ir-tests` 21、`nvc-pass-tests` 15、`nvc-optimization-tests` 46、`nvc-lowering-tests` **22 groups** 全部通过；新增 `constantArithmetic` 组检查常量加/减/乘/除的 IR 形状（单边 `icmp`、原生 `i32` 运算、`*1`/`*0`/`/1`/`%1` 折叠），`ranges()` 检查 `phi i64` 存在且没有 `alloca i64`。
- 常量边界差分：15 个表达式 × 9 个边界输入（0、±1、`INT_MAX`、`INT_MIN`、`INT_MAX/2`、`INT_MIN/2` 等）逐项与 Python int32 模型对照，trap/结果全部一致；覆盖 `x+1`、`x+(-1)`、`x-1`、`x-(-1)`、`x*2`、`x*(-1)`、`x*0`、`x/1`、`x%1`、`x/(-1)`、`x/3`、`x%3`、`1+x`、`1-x`、`x*7+12`。
- 循环 SSA 差分：`range`、负步长、`break`、`continue`、嵌套循环、阶乘 6 个程序 × 6 个输入，结果全部一致。
- 参数直接绑定：可赋值参数 `x=x+1` 在 `INT_MAX` 仍正确 trap，`x+x` 在边界正确 trap；未赋值参数走 SSA 后结果不变。
- `compare_compilers.py` 重跑：三个内核的 NVC/Clang/GCC checksum 全部一致（range 15186404、branch 265364、call 799604）。
- 后端指纹正/负例：正确 manifest 编出目标文件；篡改一个字节被 `--fingerprint` 拒绝。
- `middle.contract`、`middle.ir`、`middle.passes`、`middle.optimizations`、`middle.lowering`、`middle.lower-demo`、`middle.pipeline-demo`、`compiler.interface` 8/8 通过。
- `middle.delivery` 仍因本机 Clang 21 找不到 GCC 16 的 C++ 头文件无法运行；与本次改动无关，构建使用 `--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/15` 绕过。
- 后端自带 `ctest` 的 smoke/executable/inprocess 三组在本机因 `clang-18 -fuse-ld=lld` 找不到 `ld.lld` 而失败，属于本机缺少 LLD，不是本轮改动；后端指纹和编译路径已由 `middle.contract` 的假后端契约和实际 `backend_bridge.py` 正/负例覆盖。

## 仍存在的差距

1. **源→目标文件仍未全面超过 Clang**：`many_functions` 1024 在 `--opt 2` 下 886.6 ms vs Clang 393.3 ms，`--opt 0` 下 455.6 ms；`branch_chain`/`loops` 在 `--opt 0` 下已快于 Clang。主要成本是独立 LLVM 后端对 3.58 MB/6,717 块的未完全折叠 IR 做 codegen，以及 Python 清单桥的进程开销。下一步：把清单桥改为原生 exec、对 `x*c+const` 这类线性表达式合并多次检查、减少 trap 冷块。
2. **运行期 range_sum 仍慢**：303.7 µs/次 vs Clang 15.8 µs。整数检查、测试 Runtime 的根/区域记账和测试宿主循环都在里面；`call_chain` 已持平，说明标量调用/参数改动有效。生产 Runtime 和真实负载需单独验收。
3. **`loops` 的 `mem2reg` 已不是瓶颈**：range 循环直接 SSA 后，loops 128 的优化阶段约 10 ms，完整源码→IR 18.3 ms；若继续压缩，应优先看前端 AST 构建和打印器。
4. **后端 `--opt 2` 与 `--opt 0` 是两个端点**：前者运行期代码更好，后者编译更快。报告同时保留，不把其中一个当作唯一目标；正式发布前应按目标代码质量选定后端默认档位。

## 复现

```sh
cmake --preset clang-release
cmake --build --preset clang-release --parallel
cmake -S backend -B build/backend-llvm18 -DCMAKE_BUILD_TYPE=Release \
  -DLLVM_CONFIG_EXECUTABLE=/usr/bin/llvm-config-18 \
  -DCMAKE_EXE_LINKER_FLAGS="-L/usr/lib/gcc/x86_64-linux-gnu/15"
cmake --build build/backend-llvm18 --parallel

python3 benchmarks/compile_scale.py \
  --compiler build/clang-release/nvc \
  --backend build/backend-llvm18/nova-llvm-backend \
  --output build/benchmark-compile-scale-final3 \
  --cpu 2 --backend-opt 2
python3 benchmarks/summarize_compile_scale.py \
  build/benchmark-compile-scale-final3/results.json \
  --markdown build/benchmark-compile-scale-final3/summary.md
```

源码→IR 比较不受 `--backend-opt` 影响；目标文件比较可加 `--backend-opt 0` 另测。调试时可用 `--verify-each` 恢复“每个 Pass 后全量校验”，生产交付仍由 `emitBackendIR` 做最终校验。

原始数据：

- `build/benchmark-compile-scale-baseline/results.json`：优化前。
- `build/benchmark-compile-scale-final3/results.json`：最终源码→IR + 后端 `--opt 2`。
- `build/benchmark-compile-scale-final3-opt0/results.json`：后端 `--opt 0` 目标文件。
- `build/benchmark-runtime-comparison-final3/results.json`：最终运行期/目标文件对比。
- 每个用例目录保留 `.nova`、`.cpp`、IR、目标文件和剖析产物。

## 边界

本轮优化没有改变 Nova 语言语义、Runtime ABI 版本或后端目标配置；trap 仍走 `__nova_trap`，根/区域调用仍是 `nova-runtime-v1` 接口。比较仍是三个合成内核的源码→IR 延迟，不代表完整应用或所有 Nova 特性的编译性能；源→目标文件、生成代码运行期和完整应用负载应分别验收。
