# Nova 中端架构草案

状态：设计讨论稿 v0.1；不是语言规范定稿，不是实现完成声明。

## 1. 已确认的任务约束

- C++ 项目；中端自行实现，绝不引入或链接 LLVM 源码。
- IR 尽量遵循 LLVM IR 的结构、语义和文本语法；不把“格式相似”当成兼容。
- 语言基线：`/Users/abling/workspace/nova/docs/Nova语言规范-合并版.md`。旧主规范和章节稿仅用于追溯冲突，不能覆盖本轮基线。
- 目标暂为 ARMv8；建议按 AArch64 设计，但目标操作系统、三元组、ABI 尚未冻结。
- 当前只设计中端及其输入输出契约。后续再创建中端分支、开始实现。
- 不开发词法、解析、机器指令选择、寄存器分配、汇编输出、链接器或运行时实现。

## 2. 架构边界

建议入口是经过语义分析的 AST（Typed AST），出口是经过校验的 LLVM-compatible IR 子集。

处理顺序：接收 Typed AST，检查输入契约，进行 Nova 语义降级，构造初始 IR，执行 IR 校验、规范化和优化，执行交付子集校验，输出模块及接口清单。

这里的 AST-to-IR 在 Clang 分层中通常属于代码生成层；本项目可将其纳入中端，但应明确职责。

| 接口 | 中端需要的信息 | 中端不重复完成的工作 |
|---|---|---|
| AST 输入 | 完整类型、已解析声明、确定调用目标、转换、值类别、源位置 | 解析源码、查找名字、重新选择重载 |
| 目标配置 | 指针宽度、大小端、类型布局、调用约定、目标三元组 | 选择 ARM 指令、决定物理寄存器 |
| 运行时接口 | 分配、trap、字符串、任务、流、GC 根协议的签名与效果 | 实现 GC、调度器、I/O |
| 后端输出 | 约定指令集的合法 SSA IR、布局与外部符号 | 输出机器码 |

前端完成确定性初始化、引用权限与静态生命周期检查，中端生成需要的动态检查。中端仍检查输入契约完整性，但 IR verifier 不能替代语言语义检查。完整交接结构以 `Nova-AST交接契约-单文件版.md` 的正文和内嵌 C++ 定义为准。

## 3. 自研 IR 对象模型

以下是架构建议，不代表已冻结 C++ API。

| 对象 | 职责 |
|---|---|
| IRContext | 驻留类型和常量；为单次编译提供唯一性与生命周期边界 |
| Module | 全局变量、函数、类型定义、目标配置和模块属性 |
| Type | Void、Integer、Double、Pointer、Array、Struct、Function；IR 内部允许语言没有的 i64 等类型 |
| Value | 类型、可选名称、使用列表；覆盖参数、常量、全局对象、指令 |
| User / Use | 操作数及反向使用边；支持替换全部使用，防止修改后遗留悬垂引用 |
| Function | 函数签名、参数、属性及基本块；只有声明时无函数体 |
| BasicBlock | 有序指令、唯一末尾终结指令；前驱后继从终结指令维护或按需计算 |
| Instruction | opcode、类型、操作数、父块、源位置；终结指令是其中一类 |
| IRBuilder | 插入点、类型检查、构造辅助；不承担语言重载决议 |
| Verifier | 类型、CFG、SSA、use-def、布局约束及交付子集检查 |
| Printer | 稳定、确定性的 LLVM IR 文本输出 |

所有权建议：编译会话拥有 IRContext，Module 拥有 Function/Global，Function 拥有 BasicBlock，BasicBlock 拥有 Instruction；Use 只引用 Value，不共享拥有它。所有增删改通过统一 API 更新使用关系和分析失效状态。

采用 LLVM 风格不等于照搬其全部类型系统、属性和内存模型。先明确受支持的严格子集；遇到不支持的输入必须诊断。

## 4. Typed AST 输入契约

不要求前端采用我们的 AST 内存布局；由只读适配层提供以下信息。

所有节点必须有 NodeId 和 SourceSpan。声明通过稳定 DeclId 引用，不能用字符串再次查找。类型使用规范化 TypeId，别名已经展开；源语言类型与 IR Type 分开保存。

表达式至少提供：

- TypeId、值类别（Value/Place）、可写性；void 类型和不可到达控制流单独表达，不与 Value/Place 混为一谈。
- 显式表示隐式转换、左值取值、引用绑定、临时对象物化。
- 已解析 CallTarget：普通函数、虚调用的方法身份、super 静态调用、构造函数、标准库原语、异步函数。虚表槽位由中端计算。
- 引用来源、有效期、是否逃逸；数组完整形状；字段身份；方法身份。
- 块的尾表达式单独记录；不能靠最后一个节点的类型猜是否产生块值。
- match 的模式种类显式区分 ValuePattern 和 PredicatePattern，保留书写顺序。
- break/continue 记录已解析的目标循环；return 记录目标函数。
- async/yield 所属函数、任务所属词法块、跨退出边的等待范围。

建议覆盖的节点集合：

- 声明：Module、Function、Parameter、Local、Constant、Class、Field、TypeAlias、ExternalDecl。
- 表达式：Literal、DeclRef、Load、Unary、Binary、Convert、Assign、MultiAssign、Call、Construct、Field、Index、Slice、Block、If、Match、Await。
- 语句：ExprStmt、DeclStmt、While、ForRange、ForEach、Return、Break、Continue、Yield。

这里的 Load 是适配后的语义节点，可以由适配器从前端“左值转右值”标记形成，不要求改造前端语法树。

输入失败策略：缺类型、调用目标未解析、非法权限、未完成初始化或引用检查时拒绝降级，诊断到原 SourceSpan。

## 5. 类型表示：区分值、存储和对象

| Nova 类型 | IR 计算值 | 内存存储 | 说明 |
|---|---|---|---|
| bool | i1 | i8 | load 后规范化为 i1，store 前零扩展，保持字节表示 0/1 |
| char | i8 | i8 | ASCII 约束由语义检查/运行时边界保证 |
| int | i32 | i32 | 有符号、运算溢出 trap |
| float | double | double | binary64，禁止默认 fast-math |
| void / none | void / 无 Value | 无 | none 不生成零值或空指针 |
| class C | ptr | ptr | 变量保存句柄；堆对象另有 StructLayout |
| string | 待定：{ptr, i64} 或地址形参 | 建议 16B 描述符 | 逻辑句柄与函数 ABI 表示分离 |
| array[T\|dims] | 待定：描述符值或地址 | 句柄与元素缓冲分离 | dims 在语义类型中，不能靠 ptr 恢复 |
| 显式 &T | ptr | 按别名绑定处理 | 必须区分对象地址、句柄槽位地址和元素地址 |
| Task / Stream | 待定的不透明表示 | 待定 | 必须支持暂停、恢复、结果与所属块 |

采用 opaque pointer 文本语法 `ptr`。Load/Store/GEP 保留显式元素类型信息，不能从指针类型推断被指对象。

应独立设计 TypeLowering、DataLayout、ObjectLayout、FunctionABI 四个组件。对象内存布局、局部变量存储和参数传递不能共用一个 sizeOf 结论。

## 6. 初始 IR 与 SSA

建议第一阶段用地址形式处理可变局部变量：入口块建立固定大小 alloca，读写为 load/store。引用别名复用被引用地址；聚合句柄复制不复制堆对象。

之后自行实现 mem2reg：只提升满足条件、地址不逃逸的槽位，利用支配树和支配边界插入 phi，再进行 SSA 重命名。不能被提升的内存仍保留 load/store。LLVM IR 的 SSA 不要求所有源变量都被消除为寄存器值。

表达式结果使用内部返回协议：ValueResult、PlaceResult、VoidResult、TerminatedResult。TerminatedResult 不是 LLVM Value，也不是 Nova void。

if/match 的合流 phi 只接收实际到达合流点的边；分支已经 return/trap 时不插入伪值，不在终结指令后继续写入指令。

## 7. IR 指令子集与语言降级

建议核心集合：alloca、load、store、getelementptr、整数与浮点运算、icmp、fcmp、转换、phi、call、br、ret、unreachable。聚合句柄按需支持 extractvalue/insertvalue；不支持的聚合形式先降为内存操作。

| Nova 特性 | 降级要求 |
|---|---|
| and / or | 条件跳转形成短路 CFG，禁止直接改为双侧求值 |
| xor | 先按顺序求两侧，再执行 i1 xor |
| if / match 值 | 分支及合流 phi；match 保序，不提前计算后续模式 |
| 多目标赋值 | 全部目标地址快照，然后全部右值快照，最后依序写回 |
| while | 条件块、循环体、回边和退出块 |
| for range | 参数只求值一次，正负步长分支，零步长检查；内部迭代推进溢出语义待定 |
| 索引 | 各维独立检查；检查成功后行主序偏移；保留元素类型和安全的偏移宽度 |
| 字符串比较 | 内容比较运行时调用；不能比较句柄地址 |
| 类/数组相等 | 对象身份比较；数组身份键须先固定 |
| 虚调用 | 读取 vptr 与既定槽位，按确切函数签名间接 call |
| super 调用 | 直接调用指定基类实现，不能再次虚分派 |
| 构造 | 分配、构造期 vptr 状态、显式基类构造、字段初始化、构造体 |
| await/yield | 单独的暂停降级阶段；不能当普通函数调用处理 |

整数安全算术可先采用标准 IR 展开：加减乘扩展到 i64，计算并检查 i32 范围，再截断。i32 乘积能完整放入有符号 i64；除法和取模必须先检查除零及 INT_MIN/-1，再执行 sdiv/srem。一元负也检查 INT_MIN。

这可避免第一版要求后端识别 LLVM overflow intrinsic。后续若引入 intrinsic，必须同步更新交付子集。

float→int 必须先排除 NaN/无穷并验证截断结果在范围内，随后才能 fptosi；不能先产生 poison 再检查。float 比较分别使用有序排序/相等及 unordered-not-equal，保持 NaN 规则。

不随意生成 nsw、nuw、inbounds、noalias、nonnull、noundef、readonly 或 fast-math；每项都需要语言保证及证明。只读引用允许其它别名写入对象，不能自动推导为函数全局无副作用。

trap 是带错误编号和源位置的外部 noreturn 调用，后接 unreachable。必要的检查必须在危险操作之前；优化不能把仅在执行路径上发生的 trap 提前为无条件 trap。

## 8. 自研分析与 Pass

先实现简单、显式的 ModulePass / FunctionPass 与 AnalysisManager。Pass 返回实际保留的分析；CFG 或操作数改变后使相关缓存失效。暂不追求 LLVM PassManager 的完整层次和插件系统。

基础分析：CFG、可达性、支配树、支配边界、循环信息、保守别名/调用效果信息。MemorySSA 不作为首版前置条件。

建议阶段：

1. IR 校验；删除不可达块并规范 CFG。
2. mem2reg；再次校验 SSA。
3. 与语言检查一致的常量折叠、简单指令化简、分支折叠、无副作用死代码删除。
4. 后续再加入 SCCP、GVN、循环优化、内联；每项单独验收。
5. 最终 IR 校验与后端交付子集检查。

有可见副作用、可能 trap、分配或暂停的指令不能因为结果未使用就删除。整数常量求值需避免 C++ 宿主溢出 UB；浮点折叠需精确遵循 binary64，不能直接依赖宿主 fast-math 设置。

O0 也必须完成语言语义降级和安全检查；优化不能承担程序正确性。

## 9. Verifier 与后端交付契约

交付建议：内存 Module 是本进程内部接口；`.ll` 为可审阅文本接口。自研序列化格式不能命名为 LLVM bitcode；首版不实现 `.bc`。

交付前必须满足：

- 所有操作数类型一致，use-def 双向关系正确，无已删除 Value 被引用。
- 每个定义函数的块恰有一个末尾 terminator，目标属于同一函数；phi 的来边与 CFG 一致。
- 普通定义支配使用；phi 的值在对应前驱边上可用；参数和全局值遵循各自可用范围。
- 所有 Nova 高层构造已降级；运行时符号签名明确；无未解析名字、重载集合或 AST 引用。
- 目标 triple、DataLayout、指针宽度、大小端、调用约定和 ABI 版本一致。
- 只含已约定类型、指令、属性、全局初始化形式与 intrinsic。
- 外部符号及类布局清单独立保留；不能把程序正确性寄托在后端可以忽略的 metadata 上。

后端是否自行实现同样未知，因而不能默认支持 LLVM 的完整合法 IR。后续应产出独立 `ir-contract.md`，逐项列清支持集合和限制。

## 10. 运行时相关但属于中端接口的事项

不实现运行时不等于不设计调用契约。下列契约未定时，对应功能不能宣称完成：

- 分配大小、对齐、对象身份、类型描述符与分配失败 trap。
- GC 根：活动栈、寄存器中的对象和内部指针、字符串视图的 owner、暂停任务中的捕获值。非移动 GC 仍需要知道根。
- 悬垂引用的动态检测方案：单个裸地址通常不足以判断对象是否已失效，需静态拒绝策略或运行时存活信息协议。
- 字符串内容比较、format 初始化、长度结果超出 int 的处理。
- Task/Stream 的创建、暂停、恢复、结果读取、流放弃；所有控制流离开所属块时的结构化等待。
- 栈耗尽检测接口；普通递归 LLVM IR 本身不保证可诊断的栈耗尽 trap。

异步建议先独立设计状态机及挂起帧 ABI，再降为普通函数和运行时调用；是否用状态机或有栈协程尚未确定。不能依赖 LLVM coroutine passes，因为本项目不引入 LLVM 实现。

## 11. 当前冲突与待决策清单

| 编号 | 来源/问题 | 对设计的影响与建议 |
|---|---|---|
| D01 | 合并版 §3.6 把 int→binary64 的失精阈值写成 2^24 | 全部 i32 都可精确表示为 binary64；记录规范勘误，不生成错误的失精警告 |
| D02 | §3.2 的 array 大小混合元素缓冲与 16B 句柄，且对齐只取元素对齐 | 分开定义 binding/handle/object/buffer；含 ptr 的句柄不能仅按 char 元素对齐 |
| D03 | 16B string/array 句柄与 §11.6 的对象地址传参 | ABI 可以地址传递描述符，但必须规定临时副本、句柄槽位、引用参数、返回值各自形式 |
| D04 | 裸 &array 能索引比较，却无元素类型；数组修饰名只编码 a | 必须选择静态专门化或运行时类型描述符；不同长度/元素类型的重载还存在符号碰撞问题 |
| D05 | UTF-8 索引按字节返回 char，但 char 仅 0..127 | 非 ASCII UTF-8 字节无法作为合法 char；需裁决索引结果的值域/类型 |
| D06 | string 切片返回 &string，但切片描述符本身是新临时值 | 必须区分借用视图与字符串变量槽位别名，并固定 owner 和有效期 |
| D07 | §2.4 称调用结果为右值，同时允许引用返回作别名 | 在输入 AST 中以实际返回语义区分 Place/Value，不能按语法形状硬编码 |
| D08 | §10.4 先设派生 vptr，又要求基类构造期间按基类分派 | 需要明确构造阶段的 vptr 切换协议及字段初值执行时机 |
| D09 | range 临界值后的内部递增是否属于 i32 溢出 trap | 建议内部用更宽计数，避免已结束迭代额外 trap；须先确认语言意图 |
| D10 | 浮点默认舍入已定，运行环境改变舍入模式是否允许未定 | 确定环境约束后选择普通浮点 IR 或更严格的运行时协议 |
| D11 | ARMv8 只说明架构家族，未确定 OS/ABI/后端 IR 支持 | 暂不写死 Linux/Darwin triple，不照抄当前宿主布局 |
| D12 | 第三章与合并版的多维下标、break 目标、重载查找不同 | 本轮按合并版：逗号全维下标、break 仅循环、成员同名集合遮蔽 |

## 12. 设计冻结与实施顺序

下一轮先冻结 AST 责任边界与节点信息，再冻结类型/句柄/引用和 FunctionABI；随后冻结基础 IR 对象、指令及校验规则；之后完成逐特性降级表和运行时符号表；最后与后端确认交付子集。

首个可实现里程碑：标量函数、局部变量、算术检查、if/while、普通调用、return、SSA、基础优化与文本输出。完整设计仍覆盖数组、类、字符串和异步，不把里程碑子集误称为全语言完成。

未来验证应覆盖正反两类：手工构造 Typed AST 的降级测试、IR verifier 的错误输入、LLVM 风格 FileCheck 文本快照、自研解释执行或后端执行的语义对照。是否允许使用外部 LLVM 工具作可选格式验证，未获得用户要求前不作为构建依赖。

## 参考

仅参考公开规范与架构文档，不使用 LLVM 源码：

- LLVM Language Reference：https://llvm.org/docs/LangRef.html
- LLVM Opaque Pointers：https://llvm.org/docs/OpaquePointers.html
- LLVM New Pass Manager：https://llvm.org/docs/NewPassManager.html

本项目的阶段、子集和自研对象模型是架构建议，并非 LLVM 官方要求。
