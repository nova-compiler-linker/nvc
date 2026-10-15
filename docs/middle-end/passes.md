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

## 5. 当前实现状态

已建立自研 Pass 注册器、函数分析管理器与可运行管线。**3 项已在当前 IR 子集内注册并通过测试，另外 33 项尚未实现**；不表示复现 LLVM 的全部语义和输入范围。

| 注册名 | 当前能力 | 边界与失效 |
|---|---|---|
| `-verify` | 类型、use-def、所属关系、CFG、phi 与支配校验，含标量内存指令 | 只覆盖已支持的 IR 子集；只读 |
| `-domtree` | 可达性、支配关系、直接支配者、树子节点、支配边界及前驱/后继边 | 函数级分析缓存；CFG 版本变化后重算，旧快照拒绝查询；保留重复 CFG 边 |
| `-mem2reg` | 入口块标量栈槽到 SSA；确定初始化分析、活跃性裁剪、迭代支配边界插 phi、沿支配树重命名 | 依赖支配树；修改 use-def 和指令，保留 CFG 与支配树 |

`mem2reg` 仅提升直接 load/store 访问、类型一致、不逃逸且非 volatile 的标量 alloca（整数、double、ptr）。所有可达读取必须能证明之前有写入；入口之外的 alloca、有不可达使用的槽、或需为不可达前驱生成 phi 输入的槽均保留。不会将未知值替换成零或引入 undef。移除栈槽不删除计算存储值的调用及其副作用。

当前内存 IR 不支持聚合、GEP、原子或类型重解释，因此尚不能验收这些输入上的 LLVM mem2reg 行为。支配树不为不可达块构建树和支配边界；支配查询与校验器一致，将不可达使用点视为平凡满足支配条件。

入口为 `include/nvc/middle/PassManager.h`，名称可带一个前导 `-`。运行前和每个 Pass 后校验整个模块；声明函数不构建支配树。已保留但未实现的名称与未知名称分别报错，不以空跑代替实现。示例顺序 `verify → domtree → mem2reg → verify` 仅用于验证当前能力，尚未确定全部 36 项的依赖顺序或优化等级。

验收位于 `tests/middle/pass_test.cpp`：15 组测试覆盖支配/边界、缓存与失效、非法输入拒绝、直线/分支/循环提升、重复边、不可达前驱、初始化不足、逃逸、volatile、指针/double/i1、幂等性与副作用保留。其中 24 个确定性 CFG 各取 24 组输入，共 576 次独立解释执行的变换前后结果对比。IR 基础测试另见 `tests/middle/ir_test.cpp`。

文本输出虽已有确定性临时命名，`-instnamer` 尚未实现；当前 Value 无用户可编辑名称字段。其余项目按本清单保留，待依赖基础设施齐备后实现。占位接口、无条件返回“未修改”或缺少适用输入的数据结构，不视为 Pass 已完成。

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
