# 中端 Pass 最小保留集

状态：已确认的实现范围清单。保留 **36 项：8 个分析 Pass、26 个转换 Pass、2 个实用 Pass**。名称及分类按项目确定的最小保留集记录，不因参考文档新增项目而自动扩充。

中端采用 C++17 自研，不引入或链接 LLVM 源码或库。以下名称沿用 LLVM 的命名；表示本项目要实现的相应能力，不表示调用 LLVM 实现，也不表示已与 LLVM 原版达到相同覆盖范围。目标优先 x86-64；语言语义只取自 `docs/spec/`，冲突优先语言第 2、3、4 章。

## 1. 命名与计数约定

- 表中保留带 `-` 的完整名称，作为范围核对标识；内部注册名可去掉前导 `-`。
- 分析 Pass 提供事实；转换 Pass 修改 IR；实用 Pass 提供校验或命名能力。
- 本清单不是运行管线。依赖关系、执行顺序、重复运行与优化等级映射随后单独确定。
- 保留 36 项不等于有 36 项已完成；实现状态见第 5 节。
- CFG、use-def、工作队列、支配边界、分析缓存与失效机制等内部基础设施不额外计为保留 Pass，也不因此自动增列其他命名 Pass。

带前导 `-` 的拼写是本清单采用的名称记法；实际外部 `opt` 调用受 LLVM 版本和 Pass Manager 接口影响。现代管线通常使用 `-passes=...`，不能将本表解释为所有版本均接受直接 `opt -名称`。[LLVM New Pass Manager](https://llvm.org/docs/NewPassManager.html)

## 2. 分析 Pass（8）

| 编号 | LLVM 原名 | 能力名称 |
|---|---|---|
| A01 | `-basic-aa` | 基本别名分析 |
| A02 | `-basiccg` | 基本调用图 |
| A03 | `-domtree` | 支配树 |
| A04 | `-postdomtree` | 后支配树 |
| A05 | `-loops` | 自然循环信息 |
| A06 | `-scalar-evolution` | 标量演化分析 |
| A07 | `-memdep` | 内存依赖分析 |
| A08 | `-da` | 依赖分析 |

## 3. 转换 Pass（26）

| 编号 | LLVM 原名 | 能力名称 |
|---|---|---|
| T01 | `-mem2reg` | 内存到 SSA 提升 |
| T02 | `-instcombine` | 指令合并 |
| T03 | `-simplifycfg` | 控制流简化 |
| T04 | `-sccp` | 稀疏条件常量传播 |
| T05 | `-ipsccp` | 过程间稀疏条件常量传播 |
| T06 | `-gvn` | 全局值编号 |
| T07 | `-dce` | 死代码消除 |
| T08 | `-adce` | 激进死代码消除 |
| T09 | `-dse` | 死存储消除 |
| T10 | `-sroa` | 聚合标量替换 |
| T11 | `-licm` | 循环不变代码移动 |
| T12 | `-loop-simplify` | 循环规范化 |
| T13 | `-loop-rotate` | 循环旋转 |
| T14 | `-indvars` | 归纳变量规范化 |
| T15 | `-loop-unroll` | 循环展开 |
| T16 | `-inline` | 函数内联 |
| T17 | `-function-attrs` | 函数属性推导 |
| T18 | `-globalopt` | 全局对象优化 |
| T19 | `-globaldce` | 全局死代码消除 |
| T20 | `-deadargelim` | 死参数消除 |
| T21 | `-tailcallelim` | 尾调用消除 |
| T22 | `-reassociate` | 表达式重关联 |
| T23 | `-constmerge` | 常量合并 |
| T24 | `-internalize` | 符号内部化 |
| T25 | `-strip-dead-prototypes` | 无用函数原型清理 |
| T26 | `-strip-dead-debug-info` | 无用调试信息清理 |

## 4. 实用 Pass（2）

| 编号 | LLVM 原名 | 能力名称 |
|---|---|---|
| U01 | `-verify` | IR 校验 |
| U02 | `-instnamer` | 匿名指令命名 |

以上能力名称对应 LLVM 的 Pass 功能目录；LLVM 官方同时说明该目录更新并不频繁，外部工具实际识别列表需按其版本查询。[LLVM Passes](https://llvm.org/docs/Passes.html)

## 实施与复验顺序

这是开发与复验顺序，不是最终优化管线；每项通过编译及对应测试后继续下一项。

1. 死代码：dce → adce → globaldce → strip-dead-prototypes。
2. 内存：basic-aa → memdep → dse → mem2reg 复验 → sroa（先具备聚合 IR）。
3. 支配关系：domtree 复验 → postdomtree。
4. 循环：loops → loop-simplify → loop-rotate → scalar-evolution → da → licm → indvars → loop-unroll。
5. 其余：instcombine → simplifycfg → sccp → gvn → reassociate → basiccg → function-attrs → ipsccp → inline → tailcallelim → globalopt → deadargelim → constmerge → internalize → strip-dead-debug-info → instnamer。

verify 持续执行；不按登记顺序定义正式优化等级。

## 5. 当前实现状态

已建立自研 Pass 注册器、函数/模块分析管理器与可运行管线。**36 项均有当前 IR 子集的首版实现及对应测试**；这是首版覆盖验收，不表示复现 LLVM 的全部语义和输入范围。实施顺序遵循 AGENTS.md 的死代码、内存、支配关系、循环、其余项阶段，每项单独编译验证。

| 注册名 | 当前能力 | 边界与失效 |
|---|---|---|
| `-verify` | 类型、use-def、所属关系、CFG、phi 与支配校验，含标量内存指令 | 只覆盖已支持的 IR 子集；只读 |
| `-domtree` | 可达性、支配关系、直接支配者、树子节点、支配边界及前驱/后继边 | 函数级分析缓存；CFG 版本变化后重算，旧快照拒绝查询；保留重复 CFG 边 |
| `-mem2reg` | 入口块标量栈槽到 SSA；确定初始化分析、活跃性裁剪、迭代支配边界插 phi、沿支配树重命名 | 依赖支配树；修改 use-def 和指令，保留 CFG 与支配树 |
| `-dce` | 递归删除无用户的纯指令，包括非 volatile 读取和无用栈分配 | 保留所有调用、写入、volatile 读取和终结指令；保留 CFG |
| `-adce` | 从可观察根反向标记，批量删除无用 phi/计算环 | 当前保留全部控制流与无限循环，不声称完成死分支控制依赖优化 |
| `-globaldce` | 从外部可见函数追踪所有函数值引用，删除不可达内部函数及递归组 | 默认外部可见；保留地址暴露的函数；删除无使用的内部全局对象；保留公共/外部声明及地址引用 |
| `-strip-dead-prototypes` | 删除无使用的外部函数声明 | 保留全部定义与有引用的声明 |
| `-basic-aa` | 同值 MustAlias、不同栈分配 NoAlias、未逃逸局部栈槽与其他指针分离 | 未知指针、逃逸和未细化的 GEP 关系返回 MayAlias；按 IR 版本失效 |
| `-memdep` | 同块最近内存定义/阻碍；同址同类型 store/load 可提供值 | 别名、调用、volatile 保守阻碍；跨块返回 NonLocal |
| `-dse` | 删除同块内被完整覆盖且未观察的存储，以及从不读取的未逃逸局部槽存储 | 不跨未知别名、调用、volatile；保留求值调用，不处理部分覆盖 |
| `-sroa` | 拆分入口聚合 alloca 的常量路径字段，支持嵌套结构体/数组及等价路径 | 先检查整个对象，不拆逃逸或 volatile 对象；随后显式运行 mem2reg |
| `-postdomtree` | 真实/虚拟出口的后支配集合、直接后支配者与根 | 无法到出口的区域增加保守虚拟根，不从死循环推断出口必达 |
| `-loops` | 可达自然循环、嵌套层级、回边、前置块、出口及规范形式 | 不将不可约 CFG 强行解释为自然循环；按 CFG 版本失效 |
| `-loop-simplify` | 建立专用前置块、唯一回边与专用出口 | 分组拆边时保留重复边并生成合并 phi，最内层优先 |
| `-loop-rotate` | 双块、纯比较头循环旋转为带零次执行守卫的尾测循环 | 修复循环状态及退出 SSA；其他形态保持原样 |
| `-scalar-evolution` | 整数仿射 phi 的模算术递推；受限双块前测循环的常量迭代次数 | 不附加 no-wrap；不能证明无回绕或有限次数时返回未知 |
| `-da` | 同址内存的流/反/输出依赖、确定无别名的独立性、可能循环携带关系 | 未知别名/调用/volatile 保守；尚无仿射数组距离向量求解 |
| `-licm` | 有支配证明的纯整数运算、比较、GEP 的循环不变量外提 | 不外提读取、写入、调用、alloca 或 phi |
| `-indvars` | 合并同循环、同类型、同起点、同模步长的重复归纳 phi，并清理死更新 | 不改整数宽度、溢出规则或未证明的退出条件 |
| `-loop-unroll` | 完全展开已证明常量次数的双块纯比较头循环 | 最多 16 次、256 个循环体指令；同时更新 phi 状态，保留调用顺序，删除旧循环 |
| `-instcombine` | 整数常量折叠、恒等式、同值 phi、零偏移 GEP、嵌套常量合并 | 模算术，不重写浮点或补充溢出承诺；保留可观察操作 |
| `-simplifycfg` | 常量/重复分支、不可达块、单前驱直连块合并及 phi 清理 | 按边数修复 phi，不删除可达无限循环 |
| `-sccp` | Unknown/Constant/Overdefined 格与可执行边共同迭代，传播常量并清理 CFG | 内存与未知调用结果保守；不把未知格替换成零/undef |
| `-gvn` | 支配范围内纯表达式值编号，同块读取消除与存储值转发 | 分支兄弟块不互相替代；别名、调用和 volatile 阻碍内存转发 |
| `-reassociate` | 整数 add/mul 树的稳定次序与常量聚合 | 只展开单用户子树，不重排调用、不处理浮点 |
| `-basiccg` | 直接调用图、调用者/被调用者、递归 SCC 和地址暴露标记 | 间接调用与声明为未知外部行为；模块变更后重建 |
| `-function-attrs` | 内部定义的内存效果及 norecurse 推导，沿调用图传播 | 公共/声明/volatile 保守；无 noalias/readonly 借用假设，无 willreturn；任意模块 IR 变更使推导属性失效 |
| `-ipsccp` | 未暴露内部函数的恒定实参及内部函数恒定返回值传播，结合 SCCP 至稳定 | 不改公共参数，替换返回值使用时保留原调用及其副作用 |
| `-inline` | 非递归内部单块函数的实参替换与指令克隆 | 不含 alloca/phi，至多 32 条、调用者至多 256 条；保留调用求值顺序与源位置 |
| `-tailcallelim` | 将直接内部尾递归改为带参数 phi 的循环 | 仅紧邻 return 的自调用；有 alloca 的函数不变换，不跨退出等待 |
| `-globalopt` | 内部整数全局量的只读证明、初始化值读取折叠、冗余同值初始化写入及无用存储清理 | 不处理未知逃逸、volatile、其他写入或公共全局量；保守跳过浮点/聚合与外部声明；不支持 TLS |
| `-deadargelim` | 删除未暴露内部函数的无使用形参并更新全部直接调用 | 重编号剩余参数，保留实参求值副作用；不改公共或地址暴露函数 ABI |
| `-constmerge` | 合并同类型同位模式的内部只读 unnamed_addr 整数全局量 | 保留地址有意义、公共、可写和不同类型的对象 |
| `-internalize` | 按完整导出表将其余定义转为内部可见 | 必须显式 setExportedSymbols；保留声明，不猜 main、运行时入口或闭世界边界 |
| `-strip-dead-debug-info` | 从显式根、存活函数及指令追踪调试引用图，删除死记录及引用环 | 仅内存图，尚无 !dbg/DWARF 输出；独立诊断源位置始终保留 |
| `-instnamer` | 为匿名形参、块及非 void 指令写入实际名称 | 函数局部共享命名空间，保留原名并避冲突；打印器对具名值转义，声明不改名 |

`mem2reg` 仅提升直接 load/store 访问、类型一致、不逃逸且非 volatile 的标量 alloca（整数、double、ptr）。所有可达读取必须能证明之前有写入；入口之外的 alloca、有不可达使用的槽、或需为不可达前驱生成 phi 输入的槽均保留。不会将未知值替换成零或引入 undef。移除栈槽不删除计算存储值的调用及其副作用。

当前 IR 支持非空结构体、正长度数组、常量字段 GEP、动态字节 GEP 和整体聚合存取；不支持原子或无约束类型重解释。SROA 只拆分满足原有常量访问证明的聚合，动态访问保守保留。聚合拆分由 sroa 处理，mem2reg 不直接提升聚合或 GEP 访问。支配树不为不可达块构建树和支配边界；支配查询与校验器一致，将不可达使用点视为平凡满足支配条件。

入口为 `include/nvc/middle/PassManager.h`，名称可带一个前导 `-`。运行前和每个 Pass 后校验整个模块；声明函数不构建支配树。36 个注册名与保留表完全一致，未知名称拒绝执行，缺少 runner 不能静默空跑。internalize 需要调用方事先设置完整导出表；显式空表表示没有导出，而不是缺省值。正式优化等级尚未确定，示例登记顺序仅用于组合验收。

验收位于 `tests/middle/pass_test.cpp` 和 `tests/middle/optimization_test.cpp`：包括缓存/失效、每个转换的可变换与保留反例、循环边界、类型、ABI、地址身份、调用顺序、调试图与命名。24 个确定性 CFG 各取 24 组输入，共 576 次独立解释执行，比较 mem2reg 及全部 36 项后的结果；另有含循环、内部/外部调用、全局量和诊断源位置的整管线测试。IR 基础测试另见 `tests/middle/ir_test.cpp`。

Pass 新增及其必要 IR 能力均经过逐项 Debug 编译测试。首版边界之外的 LLVM 功能尚不构成已完成能力；占位接口、无条件返回“未修改”或缺少适用输入的数据结构，不视为 Pass 已完成。未适用的合法输入可保守保持原样，但必须与上述已验收的实际能力区分。

本轮验证记录：Clang 23.1.3，Debug/Release 的 4 项 CTest 全通过；直接编译检查与 ASan/UBSan 检查均通过 19 组 IR、15 组分析/SSA、46 组优化测试及示例。`nvc-pass-demo` 变换前后文本另外通过 llvm-as 独立校验；它不参与中端优化实现，也不计作完整 LLVM 兼容性证明。所有实现仍只链接 C++ 标准运行库和本项目库。

## 6. Nova 语义与交付限制

以下是本项目的实施约束，不是从 Pass 名称自动推导的行为：

- 所有优化在 Nova 语义已正确表达的 IR 上进行；优化管线不替代必要 lowering。
- 保留 trap、I/O、分配、对象身份、借用 owner、暂停/恢复及词法块等待的可观察语义。结果未使用不等于可以删除操作。
- `-reassociate`、`-instcombine`、循环变换等不得破坏已检查的整数运算或 IEEE 浮点规则；默认不启用 fast-math。
- 别名分析及 `-function-attrs` 只能输出有证据的结论；只读引用不等于全局无写入，未知外部调用按保守效果处理。
- `-internalize`、`-globaldce`、`-deadargelim` 和 `-constmerge` 必须遵守导出符号、ABI、虚表、运行时入口和可观察对象身份。未确定外部可见性时不能按闭世界删除或改签名。
- `-tailcallelim` 和 `-inline` 不能越过未完成的结构化等待或丢掉生存期要求；`-strip-dead-debug-info` 不能删除 trap 所需的诊断源位置。
- 修改 use-def、CFG、循环、调用图或内存后，按实际改动使相关分析失效。调用必要的内部算法不改变 36 项的范围计数。
- 每个 Pass 后的 IR 必须合法；交付后端前再次执行校验及交付子集检查。后端不补做 Nova 语义 lowering。

## 7. 实现与验收记录方式

后续逐项记录：作用层级、输入条件、依赖分析、变换/分析规则、保留与失效结果、语言限制、正反用例和实现状态。一次提交不能仅凭名字相同就宣称复现 LLVM 原版全部行为。

分析项需要对已知 CFG、调用或内存关系给出正确事实；转换项需要有可变换和不得变换的反例；实用项需要验证非法输入拒绝和确定性行为。仅没有触发变换的空跑不算验收。

## 8. 参考文献

1. **LLVM 的分析和转换 Pass**：项目指定的中文参考位置，<https://llvm.org.cn/docs/Passes.html>。
2. **LLVM’s Analysis and Transform Passes**：官方功能目录，<https://llvm.org/docs/Passes.html>。用于核对原名和能力范围，不复制其实现。
3. **Using the New Pass Manager**：官方 Pass/Analysis 与管线调用说明，<https://llvm.org/docs/NewPassManager.html>。

参考核对日期：2026-10-15。外部资料用于算法和工具接口参考，不覆盖 `docs/spec/` 的语言语义，也不改变中端自研范围。

**合计：8 + 26 + 2 = 36。**
