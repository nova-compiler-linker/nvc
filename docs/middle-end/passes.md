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

本清单建立时，尚未建立 Pass 注册器、分析管理器或正式运行管线，**36 项均未作为独立注册 Pass 验收完成**。

| 已有基础 | 与保留项的关系 | 尚不能声称完成的部分 |
|---|---|---|
| 自研 IR 校验函数 | `-verify` 的基础 | 当前指令子集以外的校验、管线注册及完整验收 |
| 校验器内部支配集合计算 | `-domtree` 的算法基础 | 独立支配树结果、分析缓存及失效协议 |
| 文本输出的确定性临时命名 | `-instnamer` 相关基础 | 修改 IR 名字的独立 Pass；当前 Value 尚无用户可编辑名称字段 |
| 类型、使用关系、基本块、phi、调用和分支 | 所有分析/转换的前置基础 | 内存、聚合、全局对象、调试信息等 IR 能力及各 Pass 本身 |

其余项目按本清单保留，待依赖基础设施齐备后实现。占位接口、无条件返回“未修改”或缺少适用输入的数据结构，不视为 Pass 已完成。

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
