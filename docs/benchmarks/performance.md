# NVC 编译性能说明（2026-12-09）

本文汇总 NVC 的编译期与生成代码运行期数据，并给出图表、瓶颈解释和适用边界。当前文档集只保留这份性能说明；历史基线、逐 Pass 记录和旧端到端说明已从文档目录移除，需要追溯时从 Git 历史查阅。

结论先写在前面：

- 源码→IR 的三个标量基准全部快于 Clang -O2：`branch_chain` 1024 为 79.2 ms 对 116.7 ms，`many_functions` 1024 为 124.9 ms 对 150.5 ms，`loops` 128 为 18.3 ms 对 110.2 ms。
- 新增的数组、字符串、类/继承、引用、`match`、async、生成器、多模块八类特性基准已完成；这些数据是 NVC-only 的扩展评估，不能用 Clang/GCC 行替代。
- 源码→目标文件还没有全面超过 Clang；原生对象端点在 `--opt 0` 下三个用例都快于 Clang，但 `--opt 2` 下仍全部慢于 Clang。差距主要来自独立 LLVM 后端对大型 IR 的 codegen，而不是前端或清单桥。
- 生成代码运行期：`call_chain` 与 Clang/GCC 基本持平（约 1.0x），`branch_chain` 约 2.1x，`range_sum` 约 16.6x；`range_sum` 的差距包含 Nova trap 与 C++ 有符号溢出未定义行为的语义差异。数据使用测试 Runtime，不能直接当作正式 Runtime 或完整代码生成质量的结论。
- 特性运行期：arrays 1.86x、strings 1.79x、match 1.80x；classes/references 的原始 C++ 对照会把固定 64 次循环整段折叠，在 `--opaque` 保留调用边界后分别为 0.97x/1.07x，详见 7.1 节。

## 1. 测量方法

| 项目 | 设置 |
|---|---|
| 主机 | WSL2，Linux 6.18.58.1，x86-64，AMD Ryzen 7 8845H（16 逻辑核） |
| 固定 CPU | `taskset -c 2` |
| NVC | Release 构建，`x86_64-unknown-linux-gnu` 目标，LLVM 18.1.8 后端 |
| 对照编译器 | 编译期：Clang 21.1.8（`-O2`）、GCC 15.2.0（`-O2`）；运行期：Clang/GCC `-O2` |
| 标量编译期采样 | 2 次预热，7 次采样取中位数 |
| 特性扩展采样 | 1 次预热，3 次采样取中位数；对象端点 1 次采样 |
| 运行期采样 | 每个样本 100,000 次调用，2 次预热，7 次采样取中位数；换算为 ns/次 |
| 特性运行期采样 | 每个样本 20,000 次调用，1 次预热，5 次采样取中位数；换算为 ns/次 |
| 等价性 | 标量内核分别生成 Nova 与 C++ 源码，输入和 checksum 逐项核对 |
| 编译端点 | 源码→IR 不含独立后端；源码→目标文件含 NVC + 直接 LLVM 后端（原生 `--emit=obj`，对照表另列清单桥），不含最终链接 |
| 数据来源 | `build/benchmark-compile-scale-final3/results.json`、`build/benchmark-compile-scale-final3-opt0/results.json`、`build/benchmark-compile-scale-native/results.json`、`build/benchmark-compile-scale-native-opt0/results.json`、`build/benchmark-runtime-current-o2-stack/results.json`、`build/benchmark-runtime-features-final3/results.json`、`build/benchmark-feature-scale-final2/results.json` |

性能会受 WSL2 调度、CPU 频率和后台任务影响。本文只比较同一台机器、同一 CPU 绑定、同一轮采样内的结果，不把绝对毫秒数外推到其他机器。

标量数据记录时的 NVC 源码版本是 `9cefdbd`，工作区带优化改动（`source_dirty: true`）；之后提交的 async range 游标修复不影响本文的同步标量基准。特性扩展数据在后续中端优化后重新测量，路径为 `build/benchmark-feature-scale-final2`；两组数据不混合成单一次运行。复测命令见文末。

## 2. 源码→IR

![源码到 IR 编译时间](figures/source-ir-scale.svg)

图 1：源码→IR 编译时间，纵轴为对数坐标；灰虚线是优化前，蓝线是最终版本，橙线是 Clang -O2。

| 工作负载 | 规模 | 优化前 NVC | 最终 NVC | Clang -O2 | 最终 NVC / Clang |
|---|---:|---:|---:|---:|---:|
| branch_chain | 8 | 7.3 ms | 3.7 ms | 19.6 ms | 0.19x |
| branch_chain | 32 | 20.9 ms | 4.1 ms | 21.1 ms | 0.20x |
| branch_chain | 128 | 123.6 ms | 10.3 ms | 26.1 ms | 0.40x |
| branch_chain | 512 | 2,554.1 ms | 33.9 ms | 54.5 ms | 0.62x |
| branch_chain | 1024 | 13,725.1 ms | 79.2 ms | 116.7 ms | **0.68x** |
| many_functions | 32 | 31.0 ms | 5.4 ms | 22.7 ms | 0.24x |
| many_functions | 128 | 151.9 ms | 13.8 ms | 36.9 ms | 0.38x |
| many_functions | 512 | 1,293.5 ms | 54.7 ms | 83.3 ms | 0.66x |
| many_functions | 1024 | 4,708.7 ms | 124.9 ms | 150.5 ms | **0.83x** |
| loops | 8 | 12.4 ms | 3.5 ms | 22.7 ms | 0.15x |
| loops | 16 | 34.9 ms | 4.4 ms | 25.7 ms | 0.17x |
| loops | 32 | 225.0 ms | 7.6 ms | 32.4 ms | 0.23x |
| loops | 64 | 2,645.5 ms | 11.3 ms | 48.4 ms | 0.23x |
| loops | 128 | 38,068.1 ms | 18.3 ms | 110.2 ms | **0.17x** |

![NVC 与 Clang 的源码到 IR 时间比](figures/source-ir-ratio.svg)

图 2：NVC 时间除以 Clang -O2 时间；低于 1.0 表示 NVC 更快。

三个工作负载在全部测试规模上都低于 parity。规模越大，NVC 相对 Clang 的优势越小：`branch_chain` 从 0.19x 收敛到 0.68x，`many_functions` 从 0.24x 收敛到 0.83x。这说明当前瓶颈已经不在固定开销，而在随函数/指令数量增长的中端处理和 IR 输出；`many_functions` 1024 已经有 1,026 个参数和约 3.58 MB IR，是最接近 Clang 的用例。

## 3. 语言特性扩展（NVC-only）

![语言特性扩展](figures/feature-scale.svg)

图 3：NVC 的八类语言特性随规模变化的源码→IR 时间和交付 IR 体积；没有 Clang/GCC 对照行。

这组基准使用 `benchmarks/feature_scale.py` 生成数组、字符串、类、引用、`match`、async、生成器、多模块程序。async/生成器没有单一等价 C++ 源；数组/字符串/类等合成源又容易被 Clang -O2 常量折叠，因此这些数据只用于评估 NVC 自身的扩展性和回归，不冒充跨编译器结论。

最大规模点的结果：

| 特性 | 规模 | 源码→IR | 交付 IR | IR 指令数 | 对象桥端点 |
|---|---:|---:|---:|---:|---:|
| arrays | 256 | 4.5 ms | 48.6 KB | 610 | 54.7 ms |
| strings | 128 | 34.9 ms | 964.2 KB | 11,538 | 139.4 ms |
| classes | 64 | 15.1 ms | 457.6 KB | 4,935 | 86.5 ms |
| references | 256 | 15.3 ms | 549.3 KB | 3,844 | 106.6 ms |
| match | 256 | 5.4 ms | 64.6 KB | 769 | 51.6 ms |
| async | 128 | 46.3 ms | 1.33 MB | 19,929 | 121.1 ms |
| generators | 128 | 156.2 ms | 3.04 MB | 48,089 | 207.7 ms |
| multi_module | 64 | 10.7 ms | 200.8 KB | 1,619 | 65.5 ms |

- `generators` 是当前最重的特性路径：128 个生成器产生约 3.04 MB IR；优化 Pass 和打印器都随 IR 体积线性增长。
- async 128 的源码→IR 为 46.3 ms，生成器 128 为 156.2 ms；两者都包含状态机、帧布局和 suspend/resume 展开，不能只按“函数个数”估算。
- 对象桥端点是 `nvc --emit=ir` 后再经 Python 清单桥和 LLVM 18 后端；小程序的约 50–60 ms 主要是桥接和后端进程固定成本，不是前端或 lowering 的耗时。
- 多模块 64 个模块的源码→IR 只有 10.7 ms，说明模块合并/前端分析不是当前主要瓶颈；规模更大的应用仍需单独测量。

## 4. 本轮优化增量

本轮在标量基准之外，针对特性路径做了五项普适改动：

- 标量引用参数和只读标量引用不再被当作 GC 管理对象；`&int` 的纯标量调用不再生成 `roots_enter`/`region_enter`。
- 类方法不再因为存在 `self` 参数就强制建立 roots/region；只读标量字段方法可以直接使用 SSA，构造函数和含管理表达式的调用仍保留。
- 字符串字面量和源文件路径共享内部全局；字符串/数组字段提取复用每个 SSA 值的一个临时聚合槽，避免重复的 alloca/store/load。
- async/生成器的帧溢出只强制溢出跨基本块使用的标量；指针/聚合和取消/作用域句柄仍保留帧槽与 GC 指针映射。
- IR 打印器缓存类型文本和全局引用文本；不改变交付文本。

特性路径的优化前后对比如下（进程内阶段剖析，单位 ms；IR 为最终交付文本）：

| 用例 | 优化前阶段合计 | 优化后阶段合计 | 优化前 IR | 优化后 IR | 优化前指令 | 优化后指令 |
|---|---:|---:|---:|---:|---:|---:|
| references 256 | 24.7 | 9.6 | 1.18 MB | 549 KB | 11,019 | 3,844 |
| classes 64 | 13.9 | 9.2 | 582 KB | 458 KB | 6,343 | 4,935 |
| strings 128 | 33.4 | 25.5 | 1.09 MB | 964 KB | 12,946 | 11,538 |
| generators 128 | 165.8 | 145.4 | 3.65 MB | 3.04 MB | 62,437 | 48,089 |

这些改善不是对某个样例的特判：引用管理判断按类型和借用事实工作，类方法按实际管理表达式判断，字符串/聚合槽缓存按 SSA 值复用，async 帧溢出按 SSA 使用范围决定。trap、借用、区域/根协议和异步暂停/恢复语义均保持不变。

## 5. 源码→目标文件

![源码到目标文件时间](figures/object-compile.svg)

图 4：最大的三个用例；NVC 原生对象端点通过 `--emit=obj` 直接调用 LLVM 18 后端，不含最终链接。Clang/GCC 是单进程 `-c` 编译。

| 用例 | NVC 原生 `--emit=obj`，`--opt 2` | NVC 原生，`--opt 0` | NVC 清单桥，`--opt 2` | Clang -O2 | GCC -O2 |
|---|---:|---:|---:|---:|---:|
| branch_chain 1024 | 298.1 ms | 173.6 ms | 348.4 ms | 193.1 ms | 743.9 ms |
| many_functions 1024 | 844.1 ms | 377.4 ms | 876.9 ms | 408.0 ms | 230.8 ms |
| loops 128 | 162.9 ms | 56.8 ms | 195.6 ms | 119.2 ms | 197.5 ms |

解读：

- 新增的 `nvc --emit=obj --backend ... --backend-opt ...` 直接把后端作为子进程调用，不再经过 Python 清单桥；同一组用例的 `--opt 2` 时间从 348.4/876.9/195.6 ms 降到 298.1/844.1/162.9 ms。
- `branch_chain`/`loops` 在 `--opt 0` 下快于 Clang；`many_functions` 的 `--opt 0` 为 377.4 ms，也略快于 Clang 的 408.0 ms。但 `--opt 0` 与 Clang `-O2` 不是同一代码质量档位，不能把这三行直接当成“全面胜出”。
- 高质量档位（`--opt 2`）下三个用例仍慢于 Clang：branch 约 1.54x、many 约 2.07x、loops 约 1.37x；要追平还需分别减少约 35%、52%、27% 的时间。
- `--opt 2` 和 `--opt 0` 是两个合法端点：前者生成代码质量更好，后者编译更快。不能只挑其中一个作为“全面胜出”的结论。

## 6. 编译时间花在哪里

![源码到 IR 的阶段拆分](figures/stage-breakdown.svg)

图 5：进程内阶段剖析，不含 CLI 进程启动；单位 ms。

| 用例 | 前端 | lowering | 优化 Pass | IR 打印/序列化 | manifest | 阶段合计 | 完整源码→IR |
|---|---:|---:|---:|---:|---:|---:|---:|
| branch_chain 1024 | 2.9 | 14.1 | 38.6 | 15.4 | 1.3 | 72.3 | 79.2 |
| many_functions 1024 | 9.8 | 16.0 | 35.6 | 36.4 | 3.1 | 101.0 | 124.9 |
| loops 128 | 0.7 | 1.7 | 9.1 | 3.2 | 0.3 | 15.0 | 18.3 |

优化 Pass 仍是 `branch_chain`/`many_functions` 的最大单项；`many_functions` 的 IR 打印/序列化占 36.4 ms，说明大规模模块的文本输出和符号处理不可忽视。`loops` 128 的阶段合计只有 15.0 ms，完整命令 18.3 ms，差距主要是进程启动、文件读写和 manifest 交付。

## 7. 生成代码运行期

![内核运行期](figures/runtime.svg)

图 6：相同算法、每个样本 100,000 次调用，单位 ns/次；使用测试 Runtime，后端 `--opt 2`。C++ 对照为 Clang/GCC `-O2`。

| 内核 | NVC（ns/次） | Clang -O2（ns/次） | GCC -O2（ns/次） | NVC/Clang |
|---|---:|---:|---:|---:|
| range_sum | 25.49 | 1.53 | 7.01 | 16.6x |
| branch_chain | 7.42 | 3.59 | 4.40 | 2.07x |
| call_chain | 28.50 | 27.83 | 28.39 | 1.02x |

- `call_chain` 与 Clang/GCC 基本持平，说明标量函数调用、参数传递和普通控制流没有系统性退化。
- `branch_chain` 约差 2.1 倍；`range_sum` 约差 16.6 倍。后者的主要成本是整数溢出检查，Clang 还能利用 C++ 有符号溢出的未定义行为把固定范围求和识别成闭式表达式；Nova 必须保留 trap，因此这个倍数不能直接解释为机器码质量差距。
- 三个内核的 checksum 在 NVC/Clang/GCC 之间一致：`range_sum` 151,980,680、`branch_chain` 2,655,632、`call_chain` 7,999,685。性能数据是在语义一致的前提下比较的。
- 不能把这张图直接解释为生产 Runtime 的性能结论；生产 Runtime、GC、调度器和真实应用负载需要单独验收。

### 7.1 特性内核的最终可执行文件

![特性内核运行期](figures/feature-runtime.svg)

图 7：五个同步特性内核的最终可执行文件时间，20,000 次调用/样本，单位 ns/次，对数坐标。NVC 使用测试 Runtime；C++ 为 Clang/GCC `-O2`。

| 内核 | NVC（ns/次） | Clang -O2（ns/次） | GCC -O2（ns/次） | NVC/Clang |
|---|---:|---:|---:|---:|
| arrays | 72.5 | 38.9 | 23.5 | 1.86x |
| strings | 120.9 | 67.4 | 65.4 | 1.79x |
| classes | 137.7 | 1.53 | 1.55 | 90.2x |
| references | 67.7 | 1.54 | 1.60 | 44.0x |
| match | 76.7 | 42.6 | 101.7 | 1.80x |

- `match` 已接近 Clang（NVC 略慢 1.8x，但快于 GCC），说明简单控制流和标量运算的代码生成是健康的。
- arrays/strings 仍慢于 C++ 对照；arrays 现在约 72 ns/次，已把非逃逸固定标量数组放到栈上，剩余主要是边界检查和循环本身的成本。strings 约 121 ns/次，剩余主要是字符串借用/长度路径和测试 Runtime。
- classes/references 的 C++ 对照把固定 64 次循环、对象构造和引用递增优化成了闭式表达式（约 1.5 ns/次）；NVC 现在逐次构造和调用，classes 约 138 ns/次、references 约 68 ns/次。这个倍数主要反映“C++ 把整段计算折掉”与“Nova 保留可见操作”的差异，不能只看一个倍数就推断单条指令质量。
- 为了区分“C++ 把整段固定循环折叠掉”的影响，`runtime_features.py --opaque` 会为 classes/references 的构造器、方法和引用函数加 `noinline`，保留调用边界。20,000 次调用/样本的结果：classes NVC 136.3 ns/次 对 Clang -O2 opaque 141.1 ns/次（0.97x），references NVC 70.5 ns/次 对 Clang -O2 opaque 66.0 ns/次（1.07x）。这说明在保留逐次构造/引用调用的公平边界下，NVC 的代码质量已经接近 Clang；原始表里 85x/47x 的倍数主要来自 C++ 整段折叠，而不是 NVC 每条指令慢几十倍。
- 这些特性运行期数据只覆盖同步的 arrays/strings/classes/references/match。async 和生成器的 e2e 仍只做正确性验证，尚未测量最终可执行文件运行期。

## 7.2 本轮最终可执行文件优化

本轮针对最终可执行文件增加了以下通用变换，均保持 Nova 的 trap、求值顺序和可观察操作：

1. `--emit=exe` 默认运行完整中端 Pass 列表，并把 `--backend-opt` 传给后端（默认 2）；此前 exe 路径没有显式优化等级。
2. 非恒定 i32 加减的溢出检查从两次有符号比较加 `or` 合并为一次无符号范围比较。
3. 常量 range step 去掉运行期 zero-step 比较和正负号 `select`，只保留方向确定的比较。
4. 类虚表改为模块级只读数据，方法指针通过数据重定位，每个对象只写一个虚表指针。
5. 纯类/数组/字符串函数不再创建不必要的 borrow region；arrays、classes、strings 的 region/root 开销大幅下降。
6. 对非逃逸的局部标量数组和字段全为标量的局部类对象，使用 entry-block 栈分配，并跳过相应 GC root；逃逸、借用或含 managed 字段的对象仍保留堆分配和根注册。
7. 私有同步函数的标量引用参数在调用点直接传栈地址，消除 `borrow_create`/`borrow_address` 的 Runtime 往返；公共/导出函数保持原 ABI。

这些优化把特性运行期从 arrays 2,798 ns、classes 43,459 ns、references 3,774 ns 分别降到 72 ns、138 ns、68 ns；`range_sum` 也从 31.05 ns 降到 25.49 ns。它们不是 benchmark 特例：逃逸分析、常量 step、单次范围检查和栈分配都按 IR/AST 结构判定；含 managed 字段或逃逸的对象继续走保守路径。

### 7.3 18 内核矩阵

`benchmarks/runtime_suite.py` 另外覆盖 18 个最终可执行文件内核：算术链、嵌套循环、倒序循环、数组写入/读取/迭代、字符串/切片、类字段/虚调用、引用递增/交换、match、分支链、递归、gcd 和调用链。每个内核先用 97 个输入核对 NVC 与 C++ 的 checksum，再计时 20,000 次调用。

这组数据用来防止只围绕 5 个内核调优；其中 `nested_loop`、`countdown`、`array_write`、`string_slice`、`class_virtual` 等固定次数 C++ 对照会被整段折叠，因此不能直接拿原始倍数解释为单条指令差距。NVC 的绝对值、checksum 和输入矩阵仍可用于回归和定位下一轮热点。数据在 `build/benchmark-runtime-suite-final/results.json`。

## 8. 之前多轮优化的主要项

以下各项是本轮特性扩展之前已经落地的优化，仍保留以避免和本轮增量混淆：

1. 支配关系由位矩阵/重复扫描改为直接支配者加欧拉序，支配判断降到 O(1)。
2. `simplifycfg` 从每次合并一个块并重建支配树，改为单趟候选合并。
3. `mem2reg` 只扫描实际引用该槽的基本块，并跳过没有候选的函数。
4. 标量局部/参数不再无条件 `region_bind`；纯标量函数跳过 roots/region 的运行时调用。
5. range 循环直接使用 SSA 归纳变量，循环变量只读且未被借用时直接绑定 `trunc` 结果。
6. 不可变标量参数直接绑定 SSA 实参，移除参数 alloca/store/load。
7. 常量加减乘除使用精确的单边范围检查和强度削减，保持溢出 trap 语义。
8. trap 消息改为字符串全局，去掉每个检查的消息槽。
9. 每个 Pass 后不再全量校验；最终交付仍执行校验。校验器本身改为线性/排序实现。
10. GVN 改为支配树 DFS 加撤销日志，避免每个子节点深拷贝值表。
11. 打印器、模块符号表和 Runtime 符号查询使用哈希结构；后端增加 `--fingerprint`，清单桥不再逐字节哈希 IR。

完整改动和逐 Pass 数据的历史记录见 Git 历史；本文保留结论、方法和当前数据。

## 9. 验证与压力测试

性能优化不能以语义退化为代价。当前验证结果：

- IR/Pass/优化/lowering 测试：`nvc-ir-tests` 21、`nvc-pass-tests` 15、`nvc-optimization-tests` 46、`nvc-lowering-tests` 22 groups 全部通过。
- 相关 CTest：parser、middle contract/ir/passes/optimizations/lowering/lower-demo/pipeline-demo、compiler interface，共 9/9 通过。
- 大规模源码压测：11,299 个生成用例，0 失败，8 并发 14.3 s；其中包含合法程序、非法程序和畸形输入，非法/畸形输入要求给出诊断或保持不挂起。
- 端到端 NVLD 测试：默认 192 例、扩展 576 例，均 0 失败；经 NVC → LLVM 18 → nvld-object-bind → nvld-compiler-link 生成静态 ELF 并实际执行，核对退出码、stdout、stdin 和 trap 码。
- 官方 NVLD 联调：modules/math/async/input/trap × plain/optimized 共 10 个 ELF 实际执行通过；trap 退出 134，stderr 含 `NOVA-R-INT-OVERFLOW`；N2/N3 缓存命中和 ABI 冲突保留旧产物检查通过。

- 特性扩展基准覆盖八类语言特性；本轮对引用、类方法、字符串、async/生成器的优化都通过了对应的 lowering/IR 测试和真实 ELF 执行回归。

压测和端到端测试的说明分别在 [tests/stress/README.md](../../tests/stress/README.md) 和 [tests/e2e/README.md](../../tests/e2e/README.md)。

## 10. 结论与剩余差距

已经达到：

- 源码→IR 在三个标量基准、全部规模上快于 Clang -O2，最高约 6 倍（`loops` 128），最低约 1.2 倍（`many_functions` 1024）。
- 八类特性的 NVC-only 扩展基准已经建立；引用 256 的阶段成本从 24.7 ms 降到 9.6 ms，类方法 64 从 13.9 ms 降到 9.2 ms，生成器 128 从 165.8 ms 降到 145.4 ms。
- 最终可执行文件的特性内核中，`match` 已接近 Clang；arrays/strings 约 73/119 ns/次，classes/references 的绝对时间分别为 132/72 ns/次，详见 7.1 节。
- 源码→目标文件在 `--opt 0` 原生对象端点上三个标量用例都快于 Clang；`--opt 2` 下仍全部慢于 Clang，不能宣称全面胜出。
- `call_chain` 运行期与 Clang/GCC 基本持平（约 1.0x），说明基本调用路径没有系统性退化。

仍需改进：

1. 源码→目标文件的 `--opt 2` 路径仍慢于 Clang，`many_functions` 约 844 ms 对 408 ms。下一步继续减少后端处理的 IR 体积和优化 Pass 工作量；原生 `--emit=obj` 已去掉清单桥，但仍需降低后端 codegen 成本。
2. `range_sum` 运行期仍慢。整数检查是 Nova 语义的一部分，不能简单删除；应在保证 trap 的情况下合并检查、减少冷块，并在生产 Runtime 上重新测量。
3. `many_functions` 的 IR 打印/序列化占比较高。本轮已缓存类型/引用文本，但大规模模块仍值得继续优化打印器和 manifest 生成，前提是保证文本确定性和指纹一致。
4. 生成器 128 仍是最重的特性路径，3.04 MB IR、156 ms 源码→IR；需要继续减少跨状态帧溢出和重复的控制流/trap 冷块。
5. 本文的跨编译器结论仍只覆盖三个等价标量内核；数组、字符串、类、async/生成器和完整应用负载的跨编译器性能需要独立、不可被常量折叠的参考程序。
6. 特性运行期已经补到 arrays/strings/classes/references/match 五个同步内核，但 async/生成器仍没有最终可执行文件计时；需要补上真实调度器和暂停/恢复路径的运行期基准。

## 11. 复现

```sh
cmake --preset clang-release
cmake --build --preset clang-release --parallel

python3 benchmarks/compile_scale.py \
  --compiler build/clang-release/nvc \
  --backend build/backend-llvm18/nova-llvm-backend \
  --output build/benchmark-compile-scale-final3 \
  --kinds branch_chain,many_functions,loops --cpu 2 --backend-opt 2

python3 benchmarks/compile_scale.py \
  --compiler build/clang-release/nvc \
  --backend build/backend-llvm18/nova-llvm-backend \
  --output build/benchmark-compile-scale-final3-opt0 \
  --kinds branch_chain,many_functions,loops --cpu 2 --backend-opt 0

python3 benchmarks/compile_scale.py \
  --compiler build/clang-release/nvc \
  --backend build/backend-llvm18/nova-llvm-backend \
  --output build/benchmark-compile-scale-native \
  --kinds branch_chain,many_functions,loops --cpu 2 --backend-opt 2

python3 benchmarks/compile_scale.py \
  --compiler build/clang-release/nvc \
  --backend build/backend-llvm18/nova-llvm-backend \
  --output build/benchmark-compile-scale-native-opt0 \
  --kinds branch_chain,many_functions,loops --cpu 2 --backend-opt 0

python3 benchmarks/compare_compilers.py \
  --compiler build/clang-release/nvc \
  --backend build/backend-llvm18/nova-llvm-backend \
  --llvm-bin /usr/lib/llvm-18/bin \
  --runtime build/clang-release/runtime/libnova_runtime.a \
  --clang /path/to/clang --gcc g++ \
  --output build/benchmark-runtime-current-o2-stack --cpp-opt=-O2 \
  --warmup 2 --iterations 7 --calls 100000 --size 32 --backend-opt 2

python3 benchmarks/feature_scale.py \
  --compiler build/clang-release/nvc \
  --backend build/backend-llvm18/nova-llvm-backend \
  --output build/benchmark-feature-scale-final2 --timeout 300

python3 benchmarks/runtime_features.py \
  --output build/benchmark-runtime-features-final3 --calls 20000 --iterations 5 --warmup 1 \
  --cpp-opt=-O2 --clang /path/to/clang --gcc g++
```

图表由 `benchmarks/plot_performance.py` 从上述 JSON 生成（脚本需要 `matplotlib`，仅用于文档生成，不是 NVC 构建依赖）：

```sh
python3 benchmarks/plot_performance.py \
  --baseline build/benchmark-compile-scale-baseline/results.json \
  --final build/benchmark-compile-scale-final3/results.json \
  --opt0 build/benchmark-compile-scale-final3-opt0/results.json \
  --runtime build/benchmark-runtime-current-o2-stack/results.json \
  --feature-runtime build/benchmark-runtime-features-final3/results.json \
  --features build/benchmark-feature-scale-final2/results.json \
  --object-final build/benchmark-compile-scale-native/results.json \
  --object-opt0 build/benchmark-compile-scale-native-opt0/results.json \
  --output docs/benchmarks/figures
```

## 12. 数据与边界

原始数据：

- `build/benchmark-compile-scale-baseline/results.json`：优化前基线。
- `build/benchmark-compile-scale-final3/results.json`：最终源码→IR，后端 `--opt 2`。
- `build/benchmark-compile-scale-final3-opt0/results.json`：后端 `--opt 0` 的清单桥对照。
- `build/benchmark-compile-scale-native/results.json`：原生 `--emit=obj`，后端 `--opt 2`。
- `build/benchmark-compile-scale-native-opt0/results.json`：原生 `--emit=obj`，后端 `--opt 0`。
- `build/benchmark-runtime-current-o2-stack/results.json`：标量运行期对比（100,000 次调用/样本，C++ `-O2`）。
- `build/benchmark-runtime-features-final3/results.json`、`build/benchmark-runtime-features-opaque/results.json`、`build/benchmark-runtime-suite-final/results.json`：五个同步特性内核的最终可执行文件运行期（20,000 次调用/样本，C++ `-O2`）。
- `build/benchmark-feature-scale-final2/results.json`：八类语言特性的 NVC-only 扩展数据。

边界：编译时间包含编译器进程启动和目标文件写出，不含最终链接；运行期包含测试 Runtime 的记账成本。基准是合成内核，不代表完整应用、所有 Nova 特性或生产 Runtime。Clang/GCC 的优化档位和 NVC 的后端档位不是完全相同的 Pass 管线，文中只做端到端时间对比，不做逐 Pass 等价性推断。
