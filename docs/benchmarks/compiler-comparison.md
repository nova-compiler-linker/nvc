# NVC 与 Clang/GCC 编译性能对比与瓶颈分析

> 状态：本文是优化前的基线报告，保留了当时的测量、热点定位和公平性说明。本轮优化后的结果、改动与剩余差距见 [编译性能优化报告](compiler-optimization.md)。基线原始数据已保存到 `build/benchmark-compile-scale-baseline/results.json`，优化后的数据在 `build/benchmark-compile-scale-final/results.json`。

测量日期：2026-12-09。测量对象：本仓库 `main` 上的 Release 构建（`6e8f36a` 加本轮未提交的基准/计时改动）。目标：`x86_64-unknown-linux-gnu` / ELF；NVC 中端为文档固定配置 `mem2reg, instcombine, simplifycfg, sccp, gvn, dce, verify`，LLVM 18 后端使用 `--opt 2`。

本文回答三个问题：NVC 编译这些程序要多久；与 Clang/GCC 相差多少；时间具体花在哪里、应先改什么。原始数据和逐次样本在 `build/benchmark-compile-scale/results.json`（忽略目录），运行方式见第 8 节。

## 摘要

- 小输入（几十行）NVC 与 Clang/GCC 基本持平：`branch_chain` 32 个分支时 NVC 20.9 ms，Clang -O2 26.0 ms。差距从规模变大后开始出现。
- `branch_chain` 1024 个分支：NVC 13.7 s，Clang -O2 115.6 ms，GCC -O2 743.8 ms。NVC 比 Clang 慢约 119 倍，比 GCC 慢约 18 倍，并且随规模呈约 2.2–2.4 次方增长。
- `many_functions` 1024 个函数：NVC 4.71 s，Clang -O2 142.4 ms（33 倍），GCC 230.2 ms（20 倍）。
- `loops` 128 个循环：NVC 38.1 s，Clang -O2 118.4 ms（约 322 倍），GCC 204.4 ms（186 倍）；从 32 到 128 个循环，NVC 呈约 3.6–3.9 次方增长。
- 最严重的三个热点不是前端，而是中端自身：
  1. `mem2reg` 在 `branch_chain` 1024 上花 10.56 s，但提升 0 个 alloca、插入 0 个 phi；全部七个 Pass 的 `changed` 计数为 0，优化前后 IR 逐字节相同。
  2. `simplifycfg` 在 `loops` 128 上花 37.27 s（占该用例总时间 98.8%），因为它每合并一个基本块就重建两次支配树。
  3. 一次完整编译按代码路径执行 13 次完整 IR 校验，且校验器用 O(B³) 的位矩阵计算支配关系；`branch_chain` 1024 上每次校验约 168–172 ms。
- 同一份 IR 还暴露了 lowering 的结构性问题：每个标量局部槽都被 `region_bind` 取地址、每个指针结果都被 `root_slot` 登记，导致 `mem2reg` 无法提升任何槽，也使 IR 膨胀到 Clang -O0 的约 6 倍（指令数）。这既是编译时间问题，也是生成代码运行时间和目标文件体积问题。

## 1. 测量范围与公平性

### 1.1 比较的端点

| 对比项 | NVC | Clang | GCC |
|---|---|---|---|
| 源码到 LLVM IR | `nvc --target ... -o out.ll` 加七个中端 Pass 选项（含交付 manifest） | `clang++ -O0/-O2 -S -emit-llvm` | 无文本 IR 端点 |
| 源码到目标文件 | `nvc` → `backend_bridge.py` → `nova-llvm-backend`（LLVM 18，`--opt 2`） | `clang++ -O2 -c` | `g++ -O2 -c` |

NVC 的“无 Pass”列用于分离前端、lowering 和 IR 输出：不传 `--pass`，IR 写到 stdout，因此不生成 manifest。其余 NVC 列都走真实 CLI。

### 1.2 必须说明的差异

- **语言不同**：Nova 的整数溢出必须 trap，局部变量带借用/区域/根登记；C++ 参考代码没有这些语义。这里对齐的是算法、输入域和函数结构，不是同语言编译器竞赛。
- **端点不完全相同**：NVC 的 `-o` 会同时生成 JSON manifest（含一次完整 IR 打印与校验），Clang/GCC 不生成；Clang 的 `-O2 -S -emit-llvm` 是源码到 IR 的最接近对手，GCC 只能比源码到目标文件。
- **优化强度不同**：Clang -O2 的优化能力远强于 NVC 的七个 Pass。即使如此，在本基准里 Clang 仍显著更快，说明差距不是“NVC 多做了优化”。
- **后端路径不同**：NVC 目标文件由两个进程完成（Python 清单桥 + LLVM 18 后端），Clang/GCC 在单进程内完成。小文件上这部分固定开销约 40–60 ms，见 2.4 节。
- **主机噪声**：WSL2、AMD Ryzen 7 8845H、16 逻辑 CPU；所有编译器进程用 `taskset -c 2` 绑核。测量时机器上仍有 IDE/代理等后台负载，因此采用中位数，并对大用例减少采样次数（见 8.2）。

### 1.3 工作负载

| 名称 | 结构 | 主要压测点 |
|---|---|---|
| `branch_chain(n)` | 一个函数，n 个顺序 `if n>i { sum+=1 }` | CFG 规模、逐分支的校验/数据流 |
| `many_functions(n)` | n 个叶子函数 + 一个求和入口 | 模块级函数数量、每函数固定开销、打印 |
| `loops(n)` | 一个函数，n 个顺序 `for i in range(n)` 循环 | 支配树、CFG 合并、循环相关 Pass |

规模取值：`branch_chain` 8/32/128/512/1024，`many_functions` 32/128/512/1024，`loops` 8/16/32/64/128。它们是有意压测规模的合成内核，不代表真实应用配比；结论只应外推到“同类结构的大函数/大模块”。

## 2. 编译时间结果

### 2.1 总表（中位数，毫秒）

| 工作负载 | 规模 | NVC IR | NVC 无 Pass | NVC 目标文件 | Clang -O0 IR | Clang -O2 IR | Clang -O2 目标 | GCC -O2 目标 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| branch_chain | 8 | 7.3 | 5.9 | 74.6 | 24.8 | 19.6 | 28.3 | 19.6 |
| branch_chain | 32 | 20.9 | 13.0 | 113.5 | 25.4 | 26.0 | 27.8 | 22.1 |
| branch_chain | 128 | 123.6 | 55.1 | 291.7 | 24.4 | 32.9 | 37.2 | 39.1 |
| branch_chain | 512 | 2554.1 | 343.2 | 3094.2 | 27.7 | 63.6 | 74.6 | 234.5 |
| branch_chain | 1024 | 13725.1 | 1156.9 | 14955.8 | 25.4 | 115.6 | 196.4 | 743.8 |
| many_functions | 32 | 31.0 | 17.3 | 148.8 | 18.0 | 22.2 | 31.1 | 32.6 |
| many_functions | 128 | 151.9 | 77.8 | 471.8 | 20.9 | 35.6 | 60.7 | 72.3 |
| many_functions | 512 | 1293.5 | 502.6 | 2496.8 | 32.3 | 81.6 | 194.8 | 134.7 |
| many_functions | 1024 | 4708.7 | 1357.5 | 7259.7 | 46.0 | 142.4 | 394.3 | 230.2 |
| loops | 8 | 12.4 | 7.1 | 74.1 | 17.2 | 21.8 | 24.1 | 22.4 |
| loops | 16 | 34.9 | 11.7 | 110.9 | 19.4 | 24.5 | 28.7 | 29.9 |
| loops | 32 | 225.0 | 24.0 | 327.8 | 18.0 | 31.7 | 41.0 | 47.9 |
| loops | 64 | 2645.5 | 52.4 | 2819.4 | 18.7 | 50.3 | 54.9 | 84.2 |
| loops | 128 | 38068.1 | 161.6 | 38200.1 | 22.4 | 118.4 | 121.3 | 204.4 |

### 2.2 相对倍率

下表是 `NVC IR / 对手`；小于 1 表示 NVC 更快。

| 用例 | vs Clang -O2 IR | vs Clang -O0 IR | vs GCC -O2 目标 |
|---|---:|---:|---:|
| branch_chain 32 | 0.80 | 0.82 | 0.95 |
| branch_chain 128 | 3.8 | 5.1 | 3.2 |
| branch_chain 512 | 40.2 | 92.4 | 10.9 |
| branch_chain 1024 | 118.7 | 539.8 | 18.5 |
| many_functions 512 | 15.9 | 40.0 | 9.6 |
| many_functions 1024 | 33.1 | 102.3 | 20.5 |
| loops 32 | 7.1 | 12.5 | 4.7 |
| loops 64 | 52.6 | 141.5 | 31.4 |
| loops 128 | 321.5 | 1697.5 | 186.2 |

### 2.3 规模指数

对相邻规模点做幂律拟合（`log(时间比)/log(规模比)`）：

| 区间 | NVC 指数 | 观察 |
|---|---:|---|
| branch_chain 128→512 | 2.18 | 已明显超线性 |
| branch_chain 512→1024 | 2.43 | 继续恶化，接近三次方 |
| many_functions 128→512 | 1.55 | 函数数量增长带来的模块级超线性 |
| many_functions 512→1024 | 1.86 | 接近二次方 |
| loops 32→64 | 3.56 | 四次方趋势 |
| loops 64→128 | 3.85 | 四次方 |

对照 Clang -O2 从 128 到 1024 只从 32.9 ms 增到 115.6 ms（约 1.8 次方以下的温和增长）；GCC 也从 39.1 ms 增到 743.8 ms，但仍远低于 NVC。问题不是“大输入本来就慢”，而是 NVC 的算法复杂度更高。

### 2.4 目标文件与峰值内存

| 用例 | NVC 目标文件 | Clang -O2 目标 | GCC -O2 目标 | NVC 峰值 RSS | Clang 峰值 RSS |
|---|---:|---:|---:|---:|---:|
| branch_chain 1024 | 697,624 | 29,368 | 13,064 | 55.2 MiB | 99.5 MiB |
| many_functions 1024 | 2,064,784 | 117,408 | 48,592 | 102.2 MiB | 100.4 MiB |
| loops 128 | 186,072 | 1,792 | 3,432 | 16.9 MiB | 96.4 MiB |

NVC 目标文件大 18–104 倍，直接反映了未消除的 alloca/load/store、根/区域调用和 trap 路径。峰值 RSS 不是瓶颈：NVC 比 Clang 更低或相当。

小文件上目标文件路径的固定开销也很明显：`branch_chain 8` 的 NVC IR 为 7.3 ms，而目标文件为 74.6 ms；Clang 目标文件为 28.3 ms。这部分主要是 Python 桥启动和独立后端进程，不是中端算法。

## 3. 阶段与 Pass 级剖析

`nvc-middle-bench` 在进程内分别计时前端、lowering、七 Pass 管线（`runTimed`）、`emitBackendIR`、`emitBackendManifest`，并记录每个 Pass 的本体与强制后置校验。所有数字为微秒中位数；大用例只跑 1 次剖析。

### 3.1 阶段分解

| 用例 | 前端 | lowering | 优化 | 序列化 | manifest | 输入校验 | 阶段合计 |
|---|---:|---:|---:|---:|---:|---:|---:|
| branch_chain 1024 | 7.4 | 214.7 | 12254.5 | 421.4 | 226.6 | 172.3 | 13124.6 ms |
| many_functions 1024 | 15.8 | 351.9 | 3567.6 | 454.0 | 282.6 | 179.8 | 4671.9 ms |
| loops 128 | 1.9 | 33.3 | 37720.1 | 28.0 | 19.5 | 18.2 | 37802.9 ms |

（单位 ms；`lowering` 含 lowering 结束时的一次完整校验，`序列化` 含 `emitBackendIR` 的校验加打印，`manifest` 含另一次打印和校验。）

- `branch_chain` 1024：优化占 93.4%，其中 `mem2reg` 一项 10.56 s，占优化的 86%。
- `many_functions` 1024：优化占 76.4%，`mem2reg` 1.73 s（占优化 48.6%），后置校验合计约 1.2 s（约 34%）。
- `loops` 128：优化占 99.8%，其中 `simplifycfg` 37.27 s，占该用例 98.8%。

### 3.2 逐 Pass（最大规模，毫秒）

| 用例 | Pass | 本体 | Pass 后校验 | changed | 计数 |
|---|---|---:|---:|---:|---|
| branch_chain 1024 | mem2reg | 10557.8 | 170.0 | 0 | promoted=0, phis=0 |
|  | instcombine | 6.9 | 167.3 | 0 | rewritten=0 |
|  | simplifycfg | 6.3 | 167.8 | 0 | rewritten=0 |
|  | sccp | 18.8 | 165.8 | 0 | rewritten=0 |
|  | gvn | 141.0 | 165.6 | 0 | removed=0 |
|  | dce | 6.3 | 168.9 | 0 | removed=0 |
|  | verify | 167.2 | 171.4 | 0 | — |
| many_functions 1024 | mem2reg | 1733.8 | 172.5 | 0 | promoted=0, phis=0 |
|  | instcombine | 13.2 | 174.2 | 0 | rewritten=0 |
|  | simplifycfg | 13.1 | 179.1 | 0 | rewritten=0 |
|  | sccp | 26.5 | 171.8 | 0 | rewritten=0 |
|  | gvn | 184.2 | 179.3 | 0 | removed=0 |
|  | dce | 10.4 | 175.3 | 0 | removed=0 |
|  | verify | 178.4 | 174.5 | 0 | — |
| loops 128 | mem2reg | 323.2 | 18.3 | 1 | promoted=128, phis=128 |
|  | instcombine | 1.4 | 20.5 | 1 | rewritten=128 |
|  | simplifycfg | 37270.5 | 10.0 | 1 | rewritten=896 |
|  | sccp | 2.4 | 9.1 | 0 | rewritten=0 |
|  | gvn | 10.0 | 8.9 | 0 | removed=0 |
|  | dce | 0.8 | 9.0 | 0 | removed=0 |
|  | verify | 8.7 | 8.9 | 0 | — |

两个关键事实：

1. **在 `branch_chain` 和 `many_functions` 上，七个 Pass 全部 `changed=0`。** 优化前后 `nvc.ll` 与 `nvc-no-passes.ll` 的 SHA-256 完全相同（见 4.5），也就是说这两类程序花的 12.25 s / 3.57 s 优化时间没有产生任何优化结果。
2. **在 `loops` 上，`simplifycfg` 一个 Pass 就占 37.27 s**，其余六个 Pass 加所有后置校验合计不到 0.5 s。

表中的 `changed`/`promoted` 计数来自同配置的单次 `nvc-middle-bench --iterations 1 --warmup 0` 剖析。本轮主基准的 profile 在计数输出加入前生成，因此 `results.json` 里的 profile 暂时没有这些字段；重跑 `compile_scale.py` 会一并写入。

### 3.3 三个病态案例

- **`mem2reg` 的空转**：`branch_chain` 32→128→512→1024 的 `mem2reg` 本体为 0.6 ms → 24.5 ms → 1395.5 ms → 10,557.8 ms。128→512 为 4 倍规模、57 倍时间；512→1024 为 2 倍规模、7.6 倍时间。接近三次方。与此同时 `promoted_allocas=0`。
- **`simplifycfg` 的四次方**：`loops` 32→64→128 的完整编译为 225 ms → 2645 ms → 38,068 ms；`simplifycfg` 本体为 37.27 s（128）。32→64、64→128 的规模指数分别为 3.56、3.85。
- **校验的固定税**：`branch_chain` 1024 每个 Pass 后的校验约 166–171 ms，七次约 1.18 s；加上输入校验、lowering/序列化/manifest 内部的校验，单次编译约执行 13 次完整校验，合计约 2.2 s（约占总时间 16%）。`many_functions` 1024 的校验合计约 2.1 s（约 45%）。

## 4. 根因与代码定位

### 4.1 支配关系计算是 O(B³) 位矩阵

`ir::verify` 和 `middle::DominatorTree` 各自实现了一份“完整支配集合”的迭代数据流：

- `lib/ir/Verifier.cpp:271-291`：`vector<vector<bool>> dominates(count, vector<bool>(count, true))`，外层 `while(changed)` 反复扫描所有块，每个块再扫描所有前驱的所有位。
- `lib/middle/Dominators.cpp:60-104`：同样的位矩阵；随后求直接支配者时，对每个块扫描所有候选并 `std::count` 支配集合，额外一层 O(B²)。
- `lib/middle/PassManager.cpp` 在每个 Pass 前后各调用一次 `requireVerified`；`lib/lowering/Lowering.cpp:670`、`lib/lowering/Backend.cpp:22-24`、`lib/ir/Printer.cpp:220` 又各自调用。

代价：`branch_chain` 1024 的单个函数有 5121 个基本块，单次校验约 168–172 ms；`simplifycfg` 每次重建支配树约 20 ms，而它在 896 次改写中反复重建。`many_functions` 1024 的每个函数很小，但模块级 10 万条指令仍让每次校验约 175 ms，说明校验的 `std::set`/`std::map` 全局扫描也需要优化。

标准替代方案是 Lengauer-Tarjan 或 Cooper-Harvey-Kennedy 求直接支配者，再用支配树的欧拉序做 O(1) 的 `dominates` 查询；不需要 B² 位矩阵，也不需要每次重建。

### 4.2 `mem2reg` 在检查任何槽之前就构建支配树

`lib/middle/Mem2Reg.cpp:157-166`：`promoteMemoryToRegister` 首先 `analyses.dominatorTree(function)`，然后才对 entry 块的 alloca 逐个 `promoteSlot`。在当前实现中，仅这一步就是 O(B³)。`branch_chain` 1024 的 6147 个 alloca 没有一个能提升（`promoted_allocas=0`），因为每个标量槽都被 `region_bind`/`root_slot` 取了地址，`promoteSlot` 的第一个使用检查就返回 false；于是 10.56 s 全部花在“为一棵用不上的支配树付费”。

`promoteSlot` 本身在 `lib/middle/Mem2Reg.cpp:31-119` 为每个槽重新分配 5 个长度为 B 的向量并做两轮全块不动点（必须定义、活跃性），可提升槽很多时还会再乘上槽数。`loops` 128 有 128 个可提升槽，`mem2reg` 本体 323 ms，已可见这部分成本。

### 4.3 `simplifycfg` 每次只合并一个块，却重建两次支配树

`lib/middle/CFGOptimization.cpp:24-118` 的外层是 `while(true)`；每轮：

- 第 40 行构建一次支配树找不可达块；
- 第 73 行再构建一次支配树找单前驱块；
- 合并循环在 113 行 `break`，**一轮只合并一个块**，然后回到 `while(true)` 重新开始。

因此若有 M 个可合并块，代价约为 `M × 2 × DomTree(B)`。`loops` 128 的计数器显示 `rewritten=896`，支配树约 900 块，单次重建约 20 ms，合计 37 s。把“收集所有可合并候选、一次全部合并、每轮只重建一次支配树”作为第一步，就能把支配树重建次数从 M 降到少量轮次；再把支配树算法换成近线性，两个改动叠加可把 37 s 降到 0.1 s 量级。

### 4.4 一次编译执行 13 次完整校验

按代码路径统计（`--pass` 七项 + `-o` 输出）：

1. `lowering::Lowerer::run` 结束：1 次（`Lowering.cpp:670`）；
2. `PassManager::run` 输入：1 次；
3. 七个 Pass 之后各 1 次：7 次；
4. `verify` Pass 内部又调用一次 `requireVerified`，随后通用后置校验再调用一次：多 1 次；
5. `emitBackendIR`：1 次；
6. `ir::print` 开头：1 次；
7. `emitBackendManifest` 为算指纹又调用一次 `ir::print`：1 次。

合计 13 次。前四类可以安全收敛：`verify` Pass 内部与后置重复；`emitBackendIR` 已校验后不应让 `print` 再校验；manifest 的指纹应在打印时顺带计算，而不是重新打印整模块。是否需要“每个 Pass 后都校验”应做成显式选项：发布构建只在管线边界和交付前校验，调试构建保留 `-verify-each`。

### 4.5 lowering 制造了不可优化的 IR

这是本次测量最重要的结构性发现。`branch_chain` 1024 的源文件 24.5 KB，NVC IR 4.19 MB、5121 个基本块、43,025 条指令、6147 个 alloca、6153 个 call；同一算法的 Clang -O2 IR 只有 197 KB、68 条指令（Clang -O0 是 377 KB、2048 块、7174 条指令）。NVC 的 IR 比 Clang -O0 还大约 11 倍（文本）、6 倍（指令）。

来源：

- `lib/lowering/Lowering.cpp:559` 在 `local()` 中对**每个**值局部槽调用 `region_bind`；`:584` 对每个值参数槽也调用。`region_bind` 取槽地址，等于让 alloca 逃逸，`mem2reg` 从此不能提升任何标量。
- `lib/lowering/Lowering.cpp:762` 在每次表达式求值后对指针/聚合结果调用 `rootValue`；`lib/lowering/Managed.inc:44-48` 再为它分配一个槽并调用 `root_slot`。读取一个 `int` 局部变量也会产生“取地址 + 存根槽 + root_slot + load”的序列。
- `lib/lowering/Lowering.cpp:269-287` 的 `trap()` 为每个溢出检查在入口块分配字符串槽并构造 `{ptr,i64}`；`guardedInteger` 每个算术操作生成 `icmp/icmp/or/br` 和一个 trap 块。这是必要的语言语义，但冷路径的消息构造可以在冷块或共享 helper 中完成。
- `lib/lowering/Lowering.cpp:985-986` 为每个词法块生成 `region_enter`/`region_bind`，即使块里只有标量运算。

后果是双重的：编译期，所有 Pass 都在这份膨胀且地址已逃逸的 IR 上空转；运行期，每次变量读取都多出 `root_slot`、每个块多出 `region_enter`/`region_bind`/`region_leave`。这不是“后端不优化”，而是关键信息在 lowering 阶段就被擦除了。

### 4.6 打印与 manifest 重复

- `lib/ir/Printer.cpp:75-99` 的 `FunctionPrinter` 为每个函数建立 `std::set<std::string>` 和 `std::map<const Value*, std::string>`；`reference()` 每次操作数都做一次 map 查找。
- `lib/ir/Printer.cpp:271-300` 在为函数参数打印名字时，又对**每个参数**构造一次完整的 `FunctionPrinter`；多函数模块因此有大量重复建表。
- `lib/lowering/Backend.cpp:22-24` 的 `emitBackendManifest` 为了算 FNV 指纹调用 `ir::print(module)`，而 `Pipeline.cpp:28-30` 刚刚已经打印过一次。于是同一个模块被完整打印两次、校验两次。
- 实测：`branch_chain` 1024 的序列化 421 ms + manifest 227 ms；`many_functions` 1024 为 454 ms + 283 ms（合计约 16%）。

### 4.7 GVN 的表复制与逐指令别名分析

`lib/middle/GVN.cpp:12-13` 的 `Task` 持有 `std::map<vector<size_t>, Value*> available`，第 68 行对每个支配树子节点执行 `work.push_back({*child, task.available})`，即整表深拷贝；第 33、42 行在每条 load/store 上重新构造 `BasicAliasAnalysis`。`branch_chain` 1024 的 GVN 本体 141 ms、`many_functions` 1024 为 184 ms，目前不是最大头，但随着 CFG 变宽会快速放大。应改成支配树 DFS + 撤销日志，或至少避免每条指令重新构造分析对象。

### 4.8 小文件上的工具链启动开销

`nvc_object` 在 `branch_chain 8` 上为 74.6 ms，而 `nvc_ir` 只有 7.3 ms；Clang 目标文件 28.3 ms。差额主要是 `tools/backend_bridge.py` 的 Python 解释器启动、清单校验和第二个进程。对于大量小模块的构建，这部分会盖过编译本身。这属于工具链工程问题，不是中端算法；可以在不引入 LLVM 依赖的前提下把桥接改成原生 exec，或把清单校验并入后端。

## 5. 改进方案与优先级

以下按“预期收益 / 风险”排序。预期收益基于本次阶段分解，除注明外尚未实现验证。

### P0：先做，能把最坏用例拉回可用范围

| 改动 | 具体做法 | 预期收益 | 风险/验收 |
|---|---|---|---|
| 支配树重写 | Cooper-Harvey-Kennedy 或 Lengauer-Tarjan 求 idom；支配树欧拉序做 O(1) dominance 查询；替换 `Verifier.cpp` 与 `Dominators.cpp` 的两份实现 | 单次校验 168 ms → 10 ms 量级；`mem2reg` 的支配树前置成本从 10.56 s 降到毫秒级 | 需要保留现有 `DominatorTree` 查询 API；用 `middle.ir`/`middle.passes`/`middle.optimizations` 回归 + 新增与旧实现对比的随机 CFG 测试 |
| `simplifycfg` 批量合并 | 每轮用一次支配树快照收集所有“单前驱且前驱以 br 指向它”的块，逐个合并时只做局部重查；每轮结束再重建一次支配树 | `loops` 128 的 37.3 s → 0.1 s 量级 | 合并顺序影响的 phi 更新要逐例核对；保留现有 CFG 校验 |
| `mem2reg` 惰性分析 | 先扫描 entry 的 alloca，若没有候选可提升则直接返回；对可提升槽用 worklist 做活跃性/定义性，而不是每个槽全块固定点 | 无可提升槽时 10.56 s → 毫秒级；`loops` 128 的 323 ms 也会下降 | 提升条件与现有 `promoteSlot` 完全一致；用现有 lowering/优化回归 |
| 校验策略 | 默认只在管线边界/交付前校验；新增 `-verify-each` 调试选项；删除 `verify` Pass 的内部重复校验、`emitBackendIR`/`print` 的重复校验、manifest 的重打印 | 13 次 → 5 次左右，`branch_chain` 1024 约省 1.3 s；去掉 manifest 的整次打印 | 发布构建仍必须做最终交付校验；测试覆盖非法 IR 必须仍被拒绝 |

### P1：让中端真正能优化，并降低 IR 体量

| 改动 | 具体做法 | 预期收益 | 风险/验收 |
|---|---|---|---|
| 按类型/借用事实决定 `region_bind`/`rootValue` | 标量局部槽（int/bool/char 等不可能含托管引用的类型）不绑定区域、不登记根；只为真正被借用的槽和堆指针建立 root/borrow；栈地址不作为 GC 根登记 | IR 指令/alloca 可降数倍；`mem2reg` 能真正提升标量；运行期去掉每读一次 `root_slot` | 需要逐条核对 borrow 事实与 `runtime-abi-v1` 的区域语义；用 `middle.lowering` 与行为测试验证悬垂引用仍被捕获 |
| 冷路径 outlining | 每个函数的 trap 消息构造放到冷块或共享 helper；热路径只保留检查与分支 | 分支/算术内核的 IR 与目标文件明显缩小，Pass 和打印成本同步下降 | trap 的源位置/错误码/刷新 stdout 语义必须保持；行为测试覆盖溢出路径 |
| 指纹随打印计算 | `ir::print` 增加“输出同时返回 FNV”或由 `Pipeline` 把已打印文本传给 manifest | 去掉一次完整打印 + 校验；`branch_chain` 1024 省约 0.2 s | 指纹必须与当前 `ir::print` 字节完全一致；加黄金测试 |
| 打印器优化 | 一个函数只建一次名字表；用 `vector` + 索引替代 `map<Value*,string>`；避免参数循环内重建 `FunctionPrinter` | `many_functions` 1024 的序列化+manifest 737 ms 可降一半以上 | 输出文本必须逐字节不变；用现有文本/交付测试 |

### P2：工程化与持续优化

- **GVN**：支配树 DFS + 撤销日志替代整表复制；每个函数只建一次别名分析。
- **分析缓存**：`FunctionAnalysisManager` 已有缓存，但 Pass 的 `invalidate` 过于保守；在确认 CFG 未变时保留支配树/循环信息。
- **并行**：`many_functions` 的函数彼此独立，可按函数并行跑 Pass；但当前分析管理器和模块级 Pass（globaldce/internalize 等）共享状态，需要先划清线程边界。
- **工具链**：原生桥接替代 Python 启动；小文件构建可省 40–60 ms/次。
- **校验器数据结构**：把 `std::set<const Value*>`/`std::map` 换成基于指令 ID 的稠密数组或哈希表；`many_functions` 的每次校验 175 ms 主要来自这里。

### 预期效果（按本次分解估算）

| 用例 | 当前 | 仅 P0（支配树 + simplifycfg + 校验策略） | P0+P1（再降 IR/打印） |
|---|---:|---:|---:|
| branch_chain 1024 | 13.7 s | 约 0.5–0.8 s | 约 0.2–0.4 s |
| many_functions 1024 | 4.7 s | 约 0.6–1.0 s | 约 0.3–0.5 s |
| loops 128 | 38.1 s | 约 0.3–0.6 s | 约 0.2–0.4 s |

这些是数量级估算：P0 的支配树和批量合并直接消掉 10.5 s 与 37 s 的主体；P1 再把 IR 体量、打印和运行期根操作降下来。实现后应以同一脚本复测，不把估算当验收。

## 6. 生成代码质量（次要结论）

`benchmarks/compare_compilers.py` 对三个标量内核做了运行期对比（64 位 Linux、同一 harness、每轮 10,000 次调用，size=32；NVC 链接测试 Runtime `libnova_runtime.a`，Clang/GCC 无同等运行时协议）。结果只用于说明代码形态，不作为编译器速度结论：

| 内核 | NVC 运行 ns/次 | Clang -O3 ns/次 | GCC -O3 ns/次 | NVC 目标字节 | Clang 目标字节 |
|---|---:|---:|---:|---:|---:|
| range_sum | 1967 | 1.57 | 4.57 | 2,736 | 984 |
| branch_chain | 1138 | 3.09 | 4.40 | 23,144 | 1,832 |
| call_chain | 3151 | 27.0 | 27.3 | 2,760 | 1,264 |

原因不是后端指令选择，而是 lowering 的调用序列：每个 Nova 函数入口调用 `roots_enter`/`region_enter`，每个局部读取调用 `root_slot`，每个词法块 `region_enter`/`region_bind`/`region_leave`，函数退出 `roots_leave`。测试 Runtime 的 `region_enter` 用 `make_unique<Region>`、`roots_enter` 用 `malloc`，且全局容器随调用累积，所以这组数字主要反映测试替身的记账成本；生产 Runtime 会降低常数，但**调用序列本身**仍需按 P1 修复。大用例的目标文件体积（`branch_chain` 1024 约 24 倍于 Clang、`loops` 128 约 104 倍）不受测试 Runtime 影响，是更可靠的代码质量信号。

## 7. 结论与边界

- 本次测得的是三个合成内核的编译时间；它们刻意放大了 CFG 宽度、函数数量和循环数量。不能把 119 倍/322 倍直接外推到所有 Nova 程序，但可以确定：当单个函数达到数千基本块或模块达到上千函数时，NVC 的当前中端会出现数量级退化。
- 主要瓶颈已定位到可修改的算法和 lowering 结构，不是玄学：支配树 O(B³)、`simplifycfg` 一次一合并、`mem2reg` 空转、13 次重复校验、lowering 的地址逃逸/IR 膨胀。
- 前端不是瓶颈：`branch_chain` 1024 的前端 7.4 ms，`loops` 128 为 1.9 ms。问题集中在中端和交付打印。
- 建议按 P0 → P1 实施，每个 Pass 改完立即用本基准的对应规模点复测，并保持 `middle.ir`/`middle.passes`/`middle.optimizations`/`middle.lowering` 回归通过。

## 8. 复现

### 8.1 构建

```sh
cmake --preset clang-release
cmake --build --preset clang-release --parallel
cmake -S backend -B build/backend-llvm18 -DCMAKE_BUILD_TYPE=Release \
  -DLLVM_CONFIG_EXECUTABLE=/usr/bin/llvm-config-18
cmake --build build/backend-llvm18 --parallel
```

### 8.2 编译时间基准

```sh
python3 benchmarks/compile_scale.py \
  --compiler build/clang-release/nvc \
  --backend build/backend-llvm18/nova-llvm-backend \
  --output build/benchmark-compile-scale \
  --cpu 2
python3 benchmarks/summarize_compile_scale.py \
  build/benchmark-compile-scale/results.json \
  --markdown build/benchmark-compile-scale/summary.md
```

默认规模见 `benchmarks/compile_workloads.py`；可用 `--kinds`/`--sizes` 覆盖。`--cpu` 会把编译器进程绑到指定逻辑 CPU；不传则使用宿主调度。大用例按校准时间自动减少采样次数（`results.json` 记录每个变体的 `warmup` 和 `samples_ms`）。

### 8.3 运行期对比

```sh
python3 benchmarks/compare_compilers.py \
  --compiler build/clang-release/nvc \
  --backend build/backend-llvm18/nova-llvm-backend \
  --llvm-bin /usr/lib/llvm-18/bin \
  --runtime build/clang-release/runtime/libnova_runtime.a \
  --clang clang++ --gcc g++ \
  --output build/benchmark-runtime-comparison \
  --warmup 2 --iterations 7 --calls 10000 --size 32 --backend-opt 2
```

在 Clang 默认 GCC 搜索路径不完整的发行版上，可给 `clang++` 传入 `--gcc-install-dir=<有 libstdc++.so 的 GCC 目录>`；本机为 `/usr/lib/gcc/x86_64-linux-gnu/15`。

### 8.4 原始数据

- `build/benchmark-compile-scale/results.json`：本文件全部编译时间、阶段/Pass 剖析、RSS、逐次样本、二进制/源码哈希。
- `build/benchmark-compile-scale/summary.md`：自动生成的表格。
- `build/benchmark-runtime-comparison/results.json`：运行期对比。
- 每个用例目录保留 `.nova`、`.cpp`、`nvc.ll`、`nvc-no-passes.ll`、`clang.ll`、目标文件和剖析产物。

## 附录：测量时的工作区状态

- 提交：`6e8f36ae82441460370f20bdeba06eeda7c3d747`；工作区有未提交的基准代码和 `PassManager` 计时接口改动。计时接口不改变优化行为；Release 二进制 SHA-256 记录在 `results.json` 的 `compiler_sha256`。
- 主机：`Linux 6.18.58.1-microsoft-standard-WSL2 x86_64`，AMD Ryzen 7 8845H，16 逻辑 CPU；编译器进程绑定 CPU 2。
- 工具链：Ubuntu Clang 21.1.8、GCC 15.2.0、LLVM 18.1.8（后端报告）。本机 Clang 21 默认选择 GCC 16 的搜索路径，但该目录缺少 `libstdc++.so` 开发文件；构建和基准通过 `--gcc-install-dir=/usr/lib/gcc/x86_64-linux-gnu/15`（或等价的 `-L`）绕过。这是本机工具链配置问题，不是 NVC 代码问题。
- 测量限制：WSL2 有后台负载；大用例只有 2 个计时样本（中位数）；合成内核不代表真实应用分布；C++ 不是 Nova 的语义等价实现。
