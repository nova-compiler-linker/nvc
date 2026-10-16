# Nova 前端—中端 AST 交接契约

> 实施基线：语言规则只取自 `docs/spec/`。发生冲突时，以该目录《Nova语言规范-合并版.md》的第 2、3、4 章内容为准，当前版本为 **2.0（2026-10-15 终版）**。本文是派生的接口设计，不覆盖规范，也不将规范中引用的仓库外旧文件重新引入为依据。

**版本：v1，第三轮评审稿（已按规范 2.0 修订）。状态：接口设计，尚未联合冻结。**

本文是完整、独立的交接设计文件：职责、节点、字段、语义约束、C++ 数据结构、样例、校验与未决问题均在本文件内。阅读或实现接口不需要打开其他设计文件。附录中的 C++ 代码是本稿的数据结构定义；正文是字段和组合合法性的约束，二者共同构成契约。

AST 交接设计只维护本文一份；重复的架构稿、简版契约已移除。`include/nvc/lowering/TypedAST.h` 是本文件代码块的可编译副本，`middle.contract` 自动核对一致性，不是第二份独立设计。当前尚无正式发布版本，不能将“v1”解释为双方已签字冻结。后续重新设计中端架构时，仍需遵守语言规范与双方最终确认的输入输出边界。

项目约束：项目为 C++；中端自行实现，不引入或链接 LLVM 源码；IR 尽量遵循 LLVM IR；中端承担 Nova 语义 lowering。本文仅修订前中端交接设计，不实现前端、后端或运行时。

目标约定：后端优先 x86-64；当前实现已按后端分支接口支持显式选择 `x86_64-unknown-linux-gnu` / ELF profile，DataLayout 与调用约定见 [lowering.md](lowering.md)，不从宿主平台推导。交付后端的 IR 必须已经正确表达 Nova 语言语义，后端不补做溢出/越界检查、虚调用展开或异步状态转换；它负责约定范围内的 IR 接收/验证与目标代码生成。运行时符号和交付指令子集必须明确，不能留下待后端猜测的高层操作。

## 阅读导航

1. 交接边界与交付包
2. 总体结构、ID、所有权与版本
3. 源位置与作用域
4. 语义类型与类型相等
5. 声明、符号及模块
6. 表达式公共信息、位置和值
7. 字面量、读取、转换及引用绑定
8. 运算、赋值和求值顺序
9. 调用、实参与标准库原语
10. 字段、数组与字符串
11. 块、分支与 match
12. 循环、跳转和返回
13. 类、构造与继承
14. 借用事实与跨函数摘要
15. async、await 与 yield
16. 规范化、输入校验与错误分类
17. 完整交接样例
18. 联合验收矩阵及未决事项
19. 完整 C++17 数据结构

## 1. 交接边界与交付包

### 1.1 输入是什么

交接对象是 **Typed AST：已完成语义分析，仍保留 Nova 高层语义的抽象语法树**。

例如，数组下标依旧是 IndexExpr，异步等待依旧是 AwaitExpr，整数加法依旧是 BinaryExpr(Add)。它们已经知道类型、引用权限和调用目标，但没有提前变成地址计算、trap 分支、虚表查询或状态机。

中端只读消费 AST，不重新解析源码，不重复进行名字查找和重载选择。

### 1.2 职责归属

| 内容 | 前端交付前完成 | 中端完成 |
|---|---|---|
| 词法、语法与源码错误 | 是 | 否 |
| 声明、作用域、名字绑定 | 是 | 检查绑定信息完整性 |
| 类型推导、类型检查、重载选择 | 是 | 映射为 IR 类型 |
| 隐式转换、按值读取、引用绑定 | 在 AST 中显式表达 | 转成相应 IR |
| const、访问级别、override 合法性 | 是 | 使用前端已确认的权限 |
| 确定性初始化、返回路径 | 是 | 不用零初始化掩盖错误 |
| 静态引用生存期与逃逸检查 | 是 | 保留 owner、生成约定的动态验证 |
| sizeof、字段偏移、对象布局 | 提供字段及语义类型 | 是 |
| 虚表槽位与间接调用 | 提供方法身份和重写关系 | 是 |
| 溢出、除零、越界动态检查 | 识别编译期可判定的非法情况 | 是 |
| CFG、SSA、IR 优化 | 否 | 是 |
| async 暂停帧、状态机、隐式等待 | 提供高层节点和词法归属 | 是 |
| 目标 ABI、机器表示 | 不写进 AST | 中端与目标/后端契约确定 |

前端已知会触发语言要求的编译期错误时，不能交一个“带 error 节点的 AST”要求中端补救。编译期诊断哪些路径由语言规则要求求值，与优化器能否消除路径是两回事。

### 1.3 一次交接包含什么

一个 TranslationUnit 包含：

- 契约版本和语义基线版本。
- 源文件表、模块表、作用域表。
- 规范化语义类型表。
- 声明表、表达式表、语句表。
- 借用事实及函数语义摘要。
- 本次需要生成代码的 primary_modules。
- 已完成语义检查的生产方声明，以及尚未解决的问题记录。

同一交接包可含多个模块；导入依赖可以只带接口声明，不必附带函数体。primary_modules 决定本次生成哪些模块，避免把依赖库重复生成一遍。

### 1.4 交接成功的定义

类型、符号、转换和权限信息已经足够，使中端无需查原始名字或猜测语言语义就能 lowering；当前功能配置支持全部使用特性；没有未裁决的语义问题影响该交接包。

### 1.5 本次修订的规范对照

下列小节号均指 `docs/spec/Nova语言规范-合并版.md` 内部编号，不是语言章节编号。该文件合并了语言第 2、3、4 章。

| 规范条款 | 交接规则 |
|---|---|
| §3.3、§3.6、§4.4，S-31 | char 值域 0–255，源码字符字面量仍限 ASCII；char 可按无符号字节直接比较，算术前须显式转 int |
| §3.5、§9.1，S-35/S-41 | 定长数组、已知元素省长度形参、全省略数组形参分开表示；禁数组元素再次为数组 |
| §4.10，S-38 | 字符串视图可索引和再次切片；显式引用绑定及 let 推导引用均合法 |
| §3.3，S-48 | none 字面量仅在 return none 或块尾表达式；不是任意位置的普通表达式语句 |
| §5.3，S-34 | 含关系、相等或逻辑运算符的模式标记 PredicatePattern；其余值模式按相等匹配 |
| §8.1、§12.2–§12.3，S-32/S-44 | 普通/异步函数统一推导结果，生成器元素类型必须显式；yield 只作为跳转类语句 |
| §3.6、§8.2，S-33/S-36 | let、赋值、实参和 return 保留允许的提升与类上转；重载按确定顺序解析 |
| §11.5，S-42/S-47 | uni::exit 为明确原语，进程退出码取二补数低 8 位 |

第 1 章与上述规则冲突的回绕、默认零值、禁止重载、禁用异步、ASCII 字符串、可写字符串下标等描述均不采用。未冲突的符合性、诊断和工具义务继续有效。规范疑点、运行时接口未定和当前实现尚不支持必须分开记录，不能把已定语言功能重新标成语言未定。

### 1.6 第 5、6 章核对与适用边界

本次同时核对 `docs/spec/Nova 语言第五章标准库规范草稿.md` 与 `docs/spec/第六章.md`。前者包含正式措辞、补全稿和候选扩展等不同状态；后者按“第几页”组织，含文法讲解和资料性索引。两者都属于本地规范资料，但不覆盖第 2、3、4 章，文档中的追加/改写建议也不是本次编辑指令。

第五章内部的“第 3、4、6 章”是该标准库文档自己的编号，不享有语言第 2、3、4 章的冲突优先级。

| 第 5、6 章条目 | 冲突或补充 | 本契约采用方式 |
|---|---|---|
| 第五章 §1.1：核心只定义语法，全部运行语义由库定义 | 与合并版整数、引用、对象和 async 语义冲突 | 语言语义仍由合并版确定，中端生成必要检查，不推给未约定的库实现 |
| 第五章 §2.2/§3.2：整数回绕、位运算、char 截低 8 位、bool(int) | 与合并版 §1.6、§3.3、§3.6 冲突 | 溢出/窄化范围失败 trap，不增加位运算或 bool 数值转换 |
| 第五章 §2.6/§3.3/§7–8：无隐式堆、数组深拷贝、内联 length 布局 | 与合并版句柄复制、动态对象、GC、16B 句柄描述冲突 | 不采用这些布局和拷贝规则；AST 只保留语义类型与句柄语义 |
| 第五章 §3.4/§7.2：ASCII、索引返回字符副本、切片栈复制 | 与 UTF-8、只读元素引用和视图冲突 | 采用合并版 §3.5、§4.10；Read 与索引位置分开 |
| 第五章 §3.3：range 返回可存储生成器且带默认参数 | 与合并版 range 非一等构造冲突 | 规范化 ForRangeStmt，不增加 RangeGenerator 类型/默认参数机制 |
| 第五章 §3.3/§6：所有退出包括 trap 前 close、取消 Future、async 白名单 | 与合并版 §12–13 的无取消、结构化等待、trap 无清理及原生阻塞规则冲突 | 不加取消状态、通用 close 清理或额外调用白名单；保留 Task/Stream 模型 |
| 第五章 §2.9：$ 开头名字保留 | 与合并版 §1.4 的普通标识符规则冲突 | $x 等名字合法，前端按合并版绑定 |
| 第五章 §3.6/§4–5：I/O、数学、解析函数契约 | 不冲突且状态明确的部分可补充库接口 | 以确定签名的普通 FunctionDecl/CallExpr 交接；成功才写入的输出效果与普通 input 区分 |
| 第五章 §8/§11：__nova_trap、退出码 134、诊断格式 | 运行时细化及部分跨文档不一致 | nova_trap 语义入口和 NOVA-E/NOVA-R 码遵循合并版；134 可作为非零退出码的实现选择，符号桥接和输出次序另记接口问题，不由 AST 硬编码 |
| 第五章 §11–20：Slice/MutSlice、泛型、u64、FileMode 枚举、扩展模块 | 文档明示候选/建议，部分语法与封闭类型集合冲突 | 不据此新增泛型、枚举、源语言指针、可空类型或可写数组切片 AST；合法普通类/函数库实体另按已批准接口描述 |
| 第六章第 3–8 页：ASCII-only、窄化文法、input(&x)、bool 转换 | 与合并版源字符/字面量/转换/引用文法冲突 | 引用由形参绑定，不增加取地址表达式；不用讲稿文字重写词法和转换 |
| 第六章第 9–13 页：无匹配必终止、for 仅 range、默认零值、main 隐式 return 0、继承用 < | 与合并版控制流、初始化、入口、继承规则冲突 | 无 else 的语句 match 可无操作结束；for 支持规定序列；main 仍需合法返回；继承使用 <- 和单继承访问规则 |
| 第六章第 16 页：资料性汇总与实现参数/容量索引 | 可作为查阅与符合性清单 | 不用转录/汇总文法覆盖合并版正文；实现参数、容量限制不伪装成 AST 语义类型 |

仅第五章或第六章之间、或它们与第 1 章之间存在矛盾而第 2–4 章未裁决时，记录待核对接口，不自行创造新的全局优先顺序；不影响当前修订中已有明确依据的节点规则。

## 2. 总体结构、ID、所有权与版本

### 2.1 表与图

| 表 | ID | 内容 |
|---|---|---|
| files | FileId | 源文件内容及显示路径 |
| modules | ModuleId | 模块身份、依赖、顶层声明 |
| scopes | ScopeId | 词法作用域父子关系 |
| types | TypeId | 规范化对象类型 |
| declarations | DeclId | 变量、函数、类与类型别名 |
| expressions | ExprId | 带类型的表达式 |
| statements | StmtId | 声明语句、循环与跳转 |
| borrows | BorrowId | 引用来源与存活约束 |

AST 的求值结构是树，语义引用形成图。例如两个不同 DeclRefExpr 可以引用同一个 DeclId；它们仍是两个不同的求值节点。

### 2.2 ID 约束

1. 表 ID 从 1 开始，`table[id.value - 1]` 对应记录；0 非法。
2. optional 表示缺失；不能同时规定“0 也表示没有”。
3. 不同类型 ID 不可隐式互换。
4. NodeId 对所有声明、表达式和语句全局唯一，只用于诊断和追踪，不索引某个表。
5. ID 只在一个 TranslationUnit 生命周期内稳定；跨包接口匹配使用模块身份和符号签名，不比较数值 ID。
6. 表记录构造完毕后只读。不得排序/删除表项而不重映射引用。
7. 循环体引用所在循环、类类型引用类声明、递归调用引用函数都是合法语义环；求值子树本身不能有环。

### 2.3 所有权

前端或适配器拥有交接包，消费期间保持有效。前端内部 AST 可以采用自己的继承体系和 arena；输出时转换为本文结构即可。

中端不得修改 AST 节点，不得在输出 IR 中长期保留指向交接包对象的裸指针。需要长期保留的字符串、源位置或类型信息由中端复制或明确共享拥有。

公共接口用 C++17 标准库，不依赖 LLVM，也不要求双方在运行时加载同一个插件。std::variant 的内存布局不是序列化格式；将来若需要独立进程交接，另定有版本的编码协议。

### 2.4 版本

contract_version 描述结构契约；semantic_baseline 描述语言结论和裁决版本。两者均需匹配。

正式冻结后，不兼容字段/节点变更升级 major；minor 扩展必须由双方明确协商，不能假定未知节点可忽略。当前为未发布的 v1 评审稿，代码版本值暂为 `{1,0}`。

## 3. 源位置与作用域

### 3.1 NodeHeader / SourceSpan

| 字段 | 含义与约束 |
|---|---|
| NodeHeader.id | 全局唯一 NodeId |
| NodeHeader.span | 对应语义构造的源位置 |
| NodeHeader.origin | Written 或 Synthesized |
| SourceSpan.file | 有效 FileId |
| begin/end | UTF-8 字节偏移，[begin,end)，满足 0 ≤ begin ≤ end ≤ 文件长度 |

合成转换可复用操作数位置；合成默认 range 参数关联 range 调用位置；隐式构造关联类声明位置。不能用无效文件号代表合成节点。

本稿偏移和索引使用 uint32_t，单源文件字节数及各表元素数必须不超出可表示范围；超限应明确诊断，不截断。行列号由源文件内容换算，不要求每个节点重复保存。

### 3.2 Scope

| kind | 用途 |
|---|---|
| Package | 包级可见性根 |
| Module | 文件/导入名归属 |
| Function | 形参及函数边界 |
| Block | 局部声明及任务归属 |
| Iteration | 单轮循环变量绑定 |
| FullExpression | 本契约中专用于一次调用期间的临时值和借用 |

parent 不能成环。每个模块的 scope 指向 Module scope，其父指向所属 Package scope。Package 记录中的 module 仅用作所属包的代表模块，不参与名字解析；同包模块共享 package_name 与 Package scope。后续若引入独立 PackageId，可在版本变更时拆分。

Function.function_scope 的父作用域是所属模块；局部函数体 Block 是其子作用域。类不是额外词法 ScopeKind，类成员归属通过 owner_class 明确表达，前端已完成成员名查找。

循环的 iterable/range 参数在外层求值，iteration_scope 及 body 位于其后；调用临时 scope 覆盖 receiver/实参求值及本次调用，嵌套调用形成嵌套 scope。这里只描述借用有效期，不引入析构语义。

task_owner 只允许指向 Block，不能指向一次调用的 FullExpression scope。

## 4. 语义类型与类型相等

### 4.1 Type 的合法变体

| 变体 | 字段 | 约束 |
|---|---|---|
| BuiltinType | kind | Void、Bool、Char、Int、Float、String |
| ClassType | declaration | 指向 ClassDecl |
| FixedArrayType | element、dimensions | 元素可存储且不得为数组，维度非空且各维正整数 |
| ArrayParameterType | optional element | 仅形参对象形状；有 element 表示 array[T]，无 element 表示裸 array；不表示动态数组 |
| TaskType | function、result | function 为 Async；result 与其结果类型一致 |
| StreamType | function、element | function 为 Generator；element 非 void |

没有 LLVM i32/ptr、未知类型、错误类型、源语言指针类型或函数值类型。中端的内部 i64 和其他机器类型不属于本表。

### 4.2 规范化和类型相等

- 同一种内置类型在一个交接包中驻留一次。
- 类类型按 ClassDecl 身份区分，不按字段结构比较。
- 定长数组按规范元素 TypeId 和全部维度区分；`array[int|2,3]` 不等于 `array[int|6]`。
- 省长度数组形参按 element 驻留；不同元素类型不协变，全省略形状独立驻留。它们与 FixedArrayType 不相等，只能在规范允许的实参绑定/转发位置按兼容规则匹配。
- 类型别名展开后引用同一个规范 TypeId，TypeAliasDecl 仅保留声明与源信息。
- Task/Stream 按生产函数和结果/元素类型驻留，是编译器内部不可书写类型。
- 模块原生接口声明里的类类型同样需要导入的 ClassDecl 身份。

前端负责驻留。中端入口可以检查明显重复或不一致的类型，但不能因数字 TypeId 不同就默默把两个结构相同类型视为可互换。

### 4.3 引用不编码为 ptr

本文把“对象是什么类型”和“如何绑定/返回”分开：

| Nova 形式 | 对象 TypeId | BindingMode |
|---|---|---|
| `x: int` | Int | Value |
| `x: string` | String | Value：复制语义句柄 |
| `x: &int` | Int | MutableAlias |
| `x: const &int` | Int | ReadOnlyAlias |
| `x: &int const` | Int | CallReadOnlyAlias |
| `x: &array[int \| 4]` | FixedArrayType(Int,[4]) | MutableAlias |
| `x: &array[int]` | ArrayParameterType(element=Int) | MutableAlias |
| `x: &array` | ArrayParameterType(element=absent) | MutableAlias |

ResultSpec.mode 为 Value、MutableBorrow 或 ReadOnlyBorrow。class/array/string 的普通句柄返回仍是 Value；显式返回别名才是 Borrow 模式，不能将二者合并。

三种引用形状不因可写性和临时绑定差异形成不同重载；Value 与 Alias 是否属于不同参数类型按语言规范的引用类型规则检查。物理参数是否用指针传输由中端 ABI 层决定。

### 4.4 数组限制

维度先保存 uint64_t 正整数，不说明目标能分配这么大的对象；元素总数、字节数和 length() 的 i32 可表示性应在目标与语言边界分别检查。乘积不能在宿主语言中静默溢出。

规范已确定三种形状，不能将全省略形状视为错误或未解析类型：

| 形状 | 允许的操作 | 交接表达 |
|---|---|---|
| array[T\|dims] | 完整下标、迭代、length、身份比较、合法转发 | FixedArrayType，保留全部维度 |
| 形参 &array[T] | 元素类型已知；下标、迭代、length、身份比较及合法转发 | ArrayParameterType(element=T)，长度/形状由实际对象携带 |
| 形参 &array | 仅 length、转发、身份比较 | ArrayParameterType(element=absent)；禁止 Index/ForEach |

省长度/全省略形状只能作为数组形参的声明类型，并允许对应形参操作产生暂态表达式类型；不能据此引入新的省长度局部数组、字段、返回值或动态数组。固定类型数组向省长度/全省略形参的匹配是参数兼容，不是类上转或元素转换。

ArrayParameterType.element 若存在，不能为 Void、数组、Task 或 Stream。FixedArrayType 的 element 同样不能是任何数组形状、Void、Task 或 Stream。裸形状不能向需要已知元素的形参转发以恢复一个从未提供的元素类型；只读权限不能在转发中提升为可写。省长度形参的运行时形状携带方式见 Runtime ABI v1，不由 AST 伪造静态长度。

## 5. 声明、符号及模块

### 5.1 Decl 公共字段

| 字段 | 含义 |
|---|---|
| node | 身份与源位置 |
| name | 原始声明名，仅用于显示及符号生成输入，不能重新名字查找 |
| module | 所属模块 |
| scope | 声明所在词法作用域 |
| owner_class | 成员所属类；非成员为空 |
| visibility | Public/Protected/Private；局部声明填 Private，仅作统一记录 |
| payload | Variable、Function、Class、TypeAlias 四者之一 |

模块顶层声明、类成员、参数、循环变量和局部变量都有独立 DeclId。遮蔽产生新声明，不覆盖旧声明。

### 5.2 VariableDecl

| 字段 | 规则 |
|---|---|
| type | 已解析对象类型，不能是 Void |
| storage | Parameter/Local/InstanceField/StaticField/GlobalConstant |
| binding | Value 或某种 Alias |
| binding_readonly | 普通绑定不能重新写入；对 Alias 表示别名绑定不重绑定 |
| object_readonly | 经此声明到达的对象不可变；不等同整个程序不存在可写别名 |
| parameter_role | Parameter 时为 User 或 Self；其他 storage 固定 User |
| initializer | 普通值初始化是 Value；别名初始化是合法 Borrow（BindReference、引用返回或 Slice）；允许无初始化的普通本地槽位，但别名必须初始化 |

Alias 的 DeclRef 表示“被引用位置”，其写权限由别名模式决定；不能因 binding_readonly=true 禁止通过可写别名修改被引用对象。

`let &v = s[0:2];` 与 `let v = s[0:2];` 在适配后都可规范为 String 类型的只读 Alias 声明，initializer 是 StringSliceExpr 的 Borrow，保留相同 owner 与生存期约束。第二种写法不是普通独立 string 副本。ReadOnlyAlias 在此表达只读视图绑定，不要求先把新视图误判为可写稳定槽位。

形参 initializer 为空，不支持默认参数。循环变量 storage=Local、binding=Value、binding_readonly=true，initializer 为空，由循环节点定义每轮初值。

InstanceField 的声明初值可为空：值字段按语言规则由中端清零，类类型字段由前端验证全部构造路径初始化。StaticField 初值必须满足语言的常量规则。GlobalConstant 不允许可变包级 let。

### 5.3 FunctionDecl

| 字段 | 含义与约束 |
|---|---|
| parameters | 用户形参 DeclId，保持源码顺序，全部指向 Parameter |
| self_parameter | 非静态实例方法和构造函数的合成 self；普通/静态函数为空 |
| result | 确定结果类型及返回模式；异步为最终结果，生成器为元素类型 |
| result_type_explicit | 是否显式写出结果/元素类型；Generator 必须 true，构造必须 false；合成默认构造也为 false |
| execution | Sync、Async 或 Generator |
| linkage | Internal、Exported、ImportedNova、ImportedNative |
| builtin | 唯一的标准库原语身份或 None |
| is_constructor/is_static | 构造与静态标志；构造不能 static/async |
| has_typed_variadic_tail | 仅已认可原语允许；尾实参各自携带类型与绑定信息 |
| overrides | 所重写的方法声明，前端已验证同签名与访问条件 |
| function_scope | 函数形参作用域 |
| body | BlockExpr 或空；Imported 函数必须为空 |

函数原型与定义合并为同一个 DeclId。当前 NodeHeader.span 选定义位置（无定义选主声明），额外声明位置可由前端自己的诊断系统保存。

构造函数 result 为 Void/Value，不能显式借用返回。Generator 的 result.type 是元素类型，函数体 return 不带普通值。Async 的调用结果不是 result.type，而是 TaskType。

省略结果类型时，Sync 和 Async 都从带值 return 统一推导；没有带值 return 才得到 Void。Generator 不能沿用这个省略规则，必须显式声明非 Void 元素类型。前端交接时 result 已经确定，中端不重新推导。

方法是否可虚分派由 visibility、is_static、is_constructor 和语言规则确定。构造函数虽为 public/protected 也不占普通虚方法槽位；private、static 不参与 override。

### 5.4 ClassDecl / TypeAliasDecl

ClassDecl.base 最多一个，保留基类 DeclId 与继承访问级别；members 按跨访问组的源码声明顺序保存。每个成员的 owner_class 都应反指该类。

TypeAliasDecl.canonical_type 是展开后的目标类型。别名不是新的机器布局或新重载身份。

### 5.5 Module / Import

package_name、module_name 是逻辑身份，不用本地绝对目录名作为 ABI 身份。Module.declarations 只列该模块顶层声明；字段和方法由类成员表列出，局部声明由 DeclStmt 引用。

Import.module 已解析到依赖模块；可见性、循环导入和别名处理已由前端完成。导入不生成运行时代码。依赖函数只声明时，中端产生外部符号引用；符号修饰规范另由 ABI 契约确定。

## 6. 表达式公共信息、位置和值

### 6.1 ExprInfo

| 字段 | 规则 |
|---|---|
| type | 规范 TypeId；Place/Borrow 时是所指对象的类型 |
| category | Value、Place、Borrow、Void |
| access | 读取、写位置、变更对象三个独立权限 |
| completion | MayComplete 或 NoNormalCompletion |
| borrow | 对存活要求有关的来源事实；Borrow 必填，Place 按存储来源提供；从受限视图取值产生的 Value 也保留来源，不能借取值操作丢掉生存期约束 |

### 6.2 分类

| 类别 | 含义 | 例子 |
|---|---|---|
| Value | 已求得的标量或语义句柄 | 1、Read(x)、普通调用返回的对象句柄 |
| Place | 可寻址位置，未隐式读取内容 | x、p.x、a[i]、已物化的临时槽位 |
| Borrow | 已完成合法绑定的别名/借用结果 | 引用实参、显式借用返回、字符串视图 |
| Void | 不提供普通值 | none、赋值、无值分支/块 |

Borrow 是语义运输分类，不要求 IR 创建新对象。读、写、再次引用绑定等消耗位置的操作可以接受合法 Borrow，但只能在存活和权限允许时使用。

### 6.3 权限

- may_read：允许通过该表达式读取所指内容。
- may_write_place：允许给这个位置赋新值。
- may_mutate_object：允许变更句柄指向对象的内容。

对标量 Value，may_write_place=false、may_mutate_object=false。对可变对象句柄 Value，may_write_place=false，但 may_mutate_object 可以为 true。Field/Index 的结果写权限需要从 receiver 传递并结合字段/元素规则计算。

权限不等于初始化状态。未初始化变量的位置可以作为 Initialize 输出参数；它不能先被 Read。前端在控制流分析中证明实际读取合法，不通过设 may_read=false 来替代分析。

### 6.4 正常完成

MayComplete 只说明存在正常完成路径，不说明一定完成。无限循环、return、trap 等路径不是 Void 值。

含 return 的 Block 可为 NoNormalCompletion；其 info.type/category 规范填 Void/Void，但分支类型合并应忽略不会正常完成的路径。中端实际 CFG 再验证可到达合流点的边，不能凭该标志制造 phi 输入。

## 7. 字面量、读取、转换及引用绑定

### 7.1 字面量

| 节点 | 字段及结果 | 约束 |
|---|---|---|
| BoolLiteral | bool value；Bool/Value | true/false |
| CharLiteral | uint8_t value；Char/Value | Written 字符字面量限 ASCII 0–127；已合法常量求值的 Synthesized 字节值可为 0–255，不能靠改 origin 放行非法源码 |
| IntLiteral | int32_t value；Int/Value | 前端已验证范围 |
| FloatLiteral | uint64_t binary64_bits；Float/Value | 不用十进制字符串或宿主打印结果传值 |
| StringLiteral | utf8_bytes；String/Value | 已解码转义，允许嵌入零字节，长度取字节数 |
| NoneLiteral | 无；Void/Void | 源码仅允许 return none 或块尾表达式；return none 规范化后不再保留 NoneLiteral；不能单独形成 none;、绑定变量、传参或参与算术 |
| ArrayLiteral | elements；确定数组类型/Value | 元素为共同目标类型的 Value，按行主序求值 |

`-2147483648` 可由前端规范为一个合法负 IntLiteral；不允许先构造超范围的正 i32 字面量再寄希望于 Unary Negate 修正。

多维字面量在源码中采用嵌套形式，前端验证每层长度一致后，适配为同一 FixedArrayType 下按行主序展平的 elements；例如 [[1,2],[3,4]] 对应 element=Int、dimensions=[2,2]、elements=[1,2,3,4]。不能生成“元素类型又是数组”的嵌套数组句柄。元素转换及从左到右求值顺序保持不变。

动态内容字面量与规范 §2.2 中“字面量静态存储”的关系仍需核对；这个问题不改变已确定的矩形形状及禁止数组元素为数组的规则。相关实现疑点见第 18.3 节。

### 7.2 DeclRefExpr

字段 declaration 指向 VariableDecl。普通变量、参数、字段的静态直接引用、常量或别名都已经绑定到唯一声明。实例字段通常使用 FieldExpr，而不是缺 receiver 的 DeclRefExpr。

结果为 Place；别名变量直接表示被引用位置。函数和类不能被 DeclRefExpr 当作普通值，函数调用和构造使用独立节点。

### 7.3 ReadExpr

字段 place 必须为相同对象类型的 Place/Borrow 且允许读取；结果为 Value。标量复制数值，class/array/string 复制句柄，不隐式深拷贝。

对借用字符串视图的 Read 只取得可使用的视图句柄，结果仍保留 BorrowFact；读取不是深拷贝、owner 转移或生存期延长，不能用 Read 包一层规避逃逸检查。

Read 是语义上的取值，不保证最后生成一条 load：中端可以从 SSA 环境得到值，也可以使用地址读取。全局常量读取可后续折叠。

### 7.4 ConvertExpr

| kind | 输入→输出 | 允许来源 |
|---|---|---|
| CharToInt | Char→Int，0–255 无符号值 | 显式；或允许提升的赋值/实参/return/比较语境 |
| IntToFloat | Int→Float | 显式或隐式 |
| FloatToInt | Float→Int | 显式，动态失败需 trap |
| IntToChar | Int→Char | 显式，只接受 0–255，范围失败需 trap |
| DerivedToBase | 派生 Class→基 Class | 基线允许的隐式上转 |

operand 是 Value；目标类型来自外层 ExprInfo.type。origin 记录 Explicit/Implicit。float→char 组合为两个转换；同型转换消去即可，无需 Identity 节点。没有 bool 数值转换、任意类强转或显式向下转换。

char 在算术语境不能偷偷插入隐式提升绕过显式 int(c) 要求；char 与 char 可直接按无符号字节比较，char 与 int/float 比较则记录规范允许的隐式提升。前端先按语境判断合法性，再记录转换。

### 7.5 MaterializeTemporaryExpr

value 是 Value，结果为同型 Place。lifetime_scope 指向所服务调用的 FullExpression scope；仅为 &T const 的合法临时绑定等明确规则使用。

物化本身不延长到外层函数或程序结束，不复制底层类对象；中端分配需要的句柄/数值槽位。其 BorrowFact 不能被标为允许逃逸的静态存储。

### 7.6 BindReferenceExpr

place 为可绑定 Place/Borrow；mode 只能是 MutableAlias、ReadOnlyAlias、CallReadOnlyAlias，不能是 Value。结果为同型 Borrow。

MutableAlias 要求可写稳定位置；ReadOnlyAlias 要求稳定位置；CallReadOnlyAlias 可以绑定调用期物化临时位置。源位置是否稳定、临时是否逃逸由前端检查，借用来源由 BorrowFact 保留。

## 8. 运算、赋值和求值顺序

### 8.1 UnaryExpr

| op | 输入 | 结果 |
|---|---|---|
| Plus/Negate | Int 或 Float 的 Value | 同类型 Value |
| Not | Bool Value | Bool Value |

整数负号的溢出由中端检查，浮点负号保留 IEEE 符号语义。

### 8.2 BinaryExpr

| op | 输入 | 结果 |
|---|---|---|
| Add/Subtract/Multiply/Divide | 同型 Int/Float，前端已插入混合提升 | 同型 Value |
| Remainder | Int、Int | Int Value |
| Less/Greater/LessEqual/GreaterEqual | 同型 Int/Float，或两个 Char 按无符号字节比较；混合 char/int/float 已插入提升 | Bool Value |
| Equal/NotEqual | 规范允许的同型数值、Char、Bool、String、类/数组；混合数值已提升 | Bool Value |
| And/Or/Xor | Bool、Bool | Bool Value |

两个操作数的求值顺序是左再右；And/Or 由中端短路，右侧只在需要时求值。不能在 lowering BinaryExpr 前无条件先 emit 两个子表达式。

string 相等按内容，class/array 相等按身份；同一个 op 并不说明所有类型可以生成同一条地址比较。

### 8.3 AssignExpr

target 是可写 Place/Borrow，value 是已转换为目标类型的 Value；整体 Void/Void。先计算目标位置，再计算 value，最后写入。别名赋值写入被引用位置，不重绑定别名。

### 8.4 MultiAssignExpr

targets 与 values 非空且等长，每项分别满足赋值目标与值约束。整体 Void/Void。

执行阶段固定为：所有目标位置从左到右求值；所有右值从左到右求值；按目标顺序写回。目标地址别名或重复合法，最后一次写入保留。不能改写成若干顺序 AssignExpr；不能让写回前移至 RHS 求值之间。

### 8.5 统一求值原则

适配器不得排序实参、索引、字段初值或模式。语义边（callee、DeclId、TypeId、borrow owner）不是额外求值边；同一 owner_value 引用不得使对象构造或函数调用再执行一次。

## 9. 调用、实参与标准库原语

### 9.1 CallExpr 字段

| 字段 | 约束 |
|---|---|
| callee | 唯一 FunctionDecl，重载决议已完成 |
| dispatch | Direct、Virtual、Super、Builtin |
| call_scope | 本次调用的 FullExpression scope |
| receiver | 实例方法必有，普通函数/静态方法为空；builtin 按约定 |
| arguments | CallArgument 列表，仅含用户实参，不含 self |
| task_owner | Async 创建任务时必有，其他为空；指向最近词法 Block |

receiver 先于所有实参求值，实参按源码顺序。callee 是已解析声明，不是一个要运行求值的函数表达式。

### 9.2 CallArgument：每个实参必须明确怎么传

| 字段 | 含义 |
|---|---|
| expression | 实际 Value 或 BindReference 生成的 Borrow |
| binding | Value / MutableAlias / ReadOnlyAlias / CallReadOnlyAlias |
| effect | None、Read、Write、ReadWrite、InitializeOnNormalReturn、InitializeOnTrueReturn |

普通固定实参的 binding 必须与形参一致，effect 与函数语义摘要一致或更精确的已验证调用事实一致。Value 实参的 effect 为 Read；它不承诺 callee 不通过复制的句柄修改对象。类型通常完全匹配，数组形参则采用第 4.4 节兼容规则：固定数组可绑定同元素的 array[T] 或裸 array；array[T] 可按规则转发为同元素省长度形状或裸形状；裸形状不能恢复元素类型。只读权限仍须匹配。

Alias 实参 expression 通常是 BindReferenceExpr，绑定模式匹配；已存在的只读字符串视图可直接作为合法 Borrow 绑定，不能因此丢掉 owner。Write 是写权限/效果说明，不自动证明未初始化变量已写；只有已认可的初始化效果可用于确定性初始化，并分别遵守正常返回/返回 true 的路径条件。

可变尾参也逐项提供 binding/effect，这解决 `input(a,b,...)` 等尾参没有固定 ParameterDecl 的问题。尾参签名与输出规则必须由受信 builtin 接口规定，前端不能任意把普通调用标成初始化原语。

### 9.3 分派方式

- Direct：普通函数、静态方法、private 成员等确定目标调用。
- Virtual：callee 是静态查找选定的方法声明，动态实现由对象与中端虚表决定。
- Super：指定基类实现直接调用；构造中的显式 super 也用此标记。
- Builtin：callee.builtin 非 None，按原语身份处理，不按函数名字符串判断。

是否异步由 FunctionDecl.execution 单独决定。例如虚异步成员仍是 Virtual，只是产生 Task。

### 9.4 receiver 与原语效果

普通 receiver 是已 Read 的类对象 Value；字符串初始化原语 Format 的 receiver 可以是未初始化字符串 Place，不能提前 Read。

receiver_effect 单独描述接收者效果，避免把 self 塞入用户参数序号；无 receiver 时必须为 None，有 receiver 时与 FunctionSemanticSummary.receiver_effect 一致。Format 的初始化效果为 InitializeOnNormalReturn；已初始化空串与未初始化槽位的合法性由前端按基线检查。若未来批准的成员接口使用 InitializeOnTrueReturn，也必须返回 Bool 并按相同条件路径规则处理；不能据此改写 Format 的语义。

### 9.5 返回类别

Sync + ResultMode.Value：普通结果为 Value，void 则为 Void。Sync + Borrow 返回：结果为 Borrow，必须带调用点实例化的来源事实。Async：结果为 TaskType/Value。Generator：结果为 StreamType/Value。

普通对象句柄返回不能误标为显式引用返回；返回句柄不需要让局部句柄槽位活到调用者使用完。

### 9.6 uni::exit

uni::exit(code: int) 对应 BuiltinOperation.ProcessExit：一个 Int/Value 实参、无 receiver、无 task_owner、结果 Void 且 NoNormalCompletion。中端按语言规则取二补数低 8 位结束进程（例如 -1→255），不能当作普通可返回函数，也不执行结构化退出等待。具体运行时符号不由前端指定。

### 9.7 原生调用

ImportedNative 声明提供相同语义类型和参数约定，但不能 async。原生 ABI 的具体签名映射由中端 ABI 层另定。不能凭“const 参数”推断原生函数无副作用、无分配、不阻塞或不 trap。

### 9.8 标准库普通函数与条件输出

math::sqrt、str::parse_int 等具有确定且不冲突签名的库函数使用普通 FunctionDecl 和 Direct Call，不必为每个库函数增加 AST opcode。其前置条件、可恢复返回值、副作用与来源摘要由批准的库接口提供；例如 sqrt 的定义域契约不能因为函数“看似纯”而丢掉可能的 trap，解析失败的 bool/哨兵值不能自动变成 trap。

第五章 §3.6 中 input_int/input_float 等 bool 成功才写入接口与合并版 uni::input 不是同一个无条件初始化原语：它们使用 ParameterEffectKind.InitializeOnTrueReturn，且 callee.result 必须是 Bool/Value。前端只有在已证明返回 true 的路径上才可认定先前未初始化的目标已写入；忽略返回值不能认定初始化成功。若目标原先已经初始化，失败路径保持原值。

InitializeOnNormalReturn 仍用于明确承诺每次正常返回都初始化的 input/format 等原语。两类效果不能混用；源代码合法性仍按经过冲突裁决的具体库声明判断，不因为本文支持字段就自动批准文档全部候选接口。

库的复杂度、资源效果和错误通路是库契约，并不意味着可以由 AST 直接推导 LLVM readonly/noalias/nounwind 等属性。未提供可靠分析时，中端保守保留调用及可观察顺序。运行时的 __nova_* 保留符号签名是 ABI 元记法，不给源语言额外开放 *u8、! 或其他未授权类型。

## 10. 字段、数组与字符串

### 10.1 FieldExpr

object 是类对象句柄 Value；field 指向可访问的 InstanceField。结果为字段类型 Place，借用事实保留 object owner，读写权限结合 receiver 与字段声明决定。

静态字段通过已解析 DeclRefExpr 表示，不给 FieldExpr 虚构 receiver。字段按身份访问，不能只给一个字段名字让中端沿基类重新查找。

### 10.2 IndexExpr

object 为数组的 Value，或 string/字符串视图的 Value/Borrow；indices 按书写顺序保存 Int Value。

- 定长数组：索引数量等于 dimensions 数量，每维单独检查，结果为元素 Place。
- ArrayParameterType(element=T)：允许下标，结果为 T Place；保留实际下标列表和实际对象的形状信息，不能擅自把多维数组改成一维线性索引。运行时形状协议由中端/运行时另定。
- ArrayParameterType(element=absent)：禁止下标，前端必须诊断；中端入口也拒绝相应 Index。
- string/字符串视图：恰好一个索引，按 UTF-8 字节取值，结果为只读 Char Place；值域 0–255，不再存在非 ASCII 字节无法表示的问题。
- 所有索引在节点中保留，不提前合成字节偏移，不生成 GEP。

对象先求值，再逐个求索引。中端不能用“最终线性偏移在缓冲内”替代逐维边界检查。

### 10.3 StringSliceExpr

string 是 String Value 或已存在的只读视图 Borrow，begin/end 是 Int Value，依次求值。结果为 String/只读 Borrow，记录 owner 和视图依赖，不复制缓冲区。合法范围为 0 ≤ begin ≤ end ≤ 当前字符串/视图字节长度，由中端生成检查。

返回的是新视图的语义借用，不能偷换成对原字符串变量槽位取地址。再次索引/切片坐标相对当前视图；新视图依赖最终 owner 及必要的中间视图来源。let 引用绑定、let 推导引用、再次索引及再次切片都是已定合法语言能力，不再标为语言未定。视图描述符、跨调用传输和根保持见 Runtime ABI v1；生产 Runtime 仍需实现与验收。

### 10.4 length

`length` 属性与 `length()` 按合并版视为同一操作，规范化为指向 ArrayLength/StringLength builtin 的 CallExpr，receiver 为对象 Value，字符串视图也可为 Borrow，结果 Int。ArrayLength 接受固定、省长度和裸数组三种形状；StringLength 对视图返回当前视图长度。AST 无需另设“字段名 length”。

## 11. 块、分支与 match

### 11.1 BlockExpr

| 字段 | 规则 |
|---|---|
| scope | 独立 Block scope |
| statements | 有序 StmtId，不隐式提供块值 |
| tail | 最多一个表达式，提供正常完成时的块值；无则 Void |

`{ x; }` 的 x 是 ExprStmt，块无值；`{ x }` 的 x 是 tail，读取时需 ReadExpr。return 之后的不可达语句可保留以供诊断，但不会让块获得正常完成值。

### 11.2 IfExpr

condition 是 Bool Value，then_block 是 BlockExpr；else_branch 为空、BlockExpr 或表示 elseif 的嵌套 IfExpr。语句语境无 else 时整体 Void；值语境要求覆盖所有正常完成路径并完全同型，不做分支间自动提升。

elseif 由适配器规范化为 else_branch 直接指向嵌套 If，不创建合成包装块。嵌套 If 的值直接成为 else 分支结果，任务仍归属实际源码词法块。

这一表示避免为了结构包装而改变局部变量可见性、块值、借用边界和任务等待时机。中端处理 else_branch 时只需接受 Block/If 两种合法节点。

### 11.3 MatchExpr

subject 只求值一次。arms 按源码顺序；每个 body 为 BlockExpr；else_block 单独存放。

ValuePattern.value 先求值，再按合适相等语义与 subject 比较；PredicatePattern.condition 本身是 Bool Value，直接判断。一个 match 的非 else 分支不能混用两类。

比较条件中显式写出的变量引用仍按 DeclId 正常读取，不由中端自动替换为 subject 值。只有 ValuePattern 的隐式相等使用预先保存的 subject。

未命中时，语句语境无 else 则正常无值结束；值语境必须有 else。后面的模式不得提前求值，也不能按范围大小排序。

## 12. 循环、跳转和返回

### 12.1 ExprStmt / DeclStmt

ExprStmt 求值并丢弃结果，保留副作用；void 表达式合法。DeclStmt 指向 Local VariableDecl 或允许的局部 TypeAliasDecl；局部函数/类不合法。变量初始化器在 DeclStmt 执行时求值，而不是遍历声明表时提前执行。

### 12.2 WhileStmt

condition 为 Bool Value，body 为 BlockExpr。每轮进入前重新求 condition，不能把它当循环外只求一次的值。body 的表达式结果丢弃；循环不提供值。

### 12.3 ForRangeStmt

variable 是独立只读 Local 声明；iteration_scope 描述循环变量；start/stop/step 全部为 Int Value；body 为 BlockExpr。

`range(n)` 补 start=0、step=1；`range(a,b)` 补 step=1。补齐节点为 Synthesized，不改实参从左到右的顺序。参数在进入循环时各求值一次，step=0 检查由中端生成，正负步长按终点不包含语义迭代。

内部推进是否允许更宽整数避免终止后的额外溢出 trap 尚未裁决；不能在 AST 层伪造一个用户赋值来提前决定。

### 12.4 ForEachStmt

kind 为 Array、String、StringSlice、Stream；iterable 只求值一次；variable 是元素类型只读值绑定；body 为 BlockExpr。类元素复制句柄，不复制对象。Array 包括 FixedArrayType 和已知 element 的 ArrayParameterType，裸数组形参不可迭代。字符串/视图按字节迭代，元素为 Char，完整值域 0–255。

Stream 的取下一元素操作可能暂停，必须处于异步函数体；range/array/string 的普通迭代本身不是调度切换点。

### 12.5 ReturnStmt

function 指向当前函数；Value 返回时 value 为同型或已转换 Value；Borrow 返回时 value 为正确模式的 BindReference/Borrow；void return 无 value。`return none;` 规范为无 value，保留 return 的源位置。

非 void 函数每条可达退出路径合法性由前端检查。返回表达式必须在块退出隐式等待前求值并暂存，等待完成后再真正返回；中端不能把返回表达式拖到等待后求值而改变可观察结果。

### 12.6 BreakStmt / ContinueStmt

loop 指向当前函数内包围此节点的最近合法循环 StmtId；不允许指向 match、其他函数或不包围该节点的循环。前端完成解析；中端根据目标块生成相应退出/回边，并处理所跨块的隐式等待。

### 12.7 YieldStmt

function 为 Generator；value 为同型元素 Value，不能是 void。yield 是跳转类语句，没有“可作为表达式使用的 none 结果”；不能出现在 let 初始化器、实参、操作数或块尾表达式中。暂停、保存结果、恢复点由中端生成。

## 13. 类、构造与继承

### 13.1 构造节点

ConstructExpr.class_decl 是实例化的类，constructor 是前端选定构造函数；call_scope 和 arguments 遵循第 9 节调用规则；结果为该 ClassType/Value。

分配、清零、构造期 vptr、基类构造、字段初值和构造体执行由中端统一安排，不要求前端写入显式分配节点。

### 13.2 字段初值只保存一次

字段初值挂在 VariableDecl.initializer 上，可引用所属类语境下的成员。前端为非静态字段初值使用类级合成 initializer_self 声明，ClassDecl.initializer_self 指向它；中端在每次构造相应类时将其绑定到正在初始化的对象。

不能把某个具体构造函数的 self DeclId 写进共享字段初值，否则另一个构造函数会引用错误函数的参数。该合成 self 为 Parameter/Self，owner_class 指向该类，scope 为类所属模块 scope；这是 Parameter 不归属具体 Function 的唯一例外，不出现在任何用户参数列表中。只要实例字段初值引用实例成员，initializer_self 就必须存在且该类只登记一个。

字段初值不得重复复制进每个构造函数体；中端按声明顺序每次构造执行一次。不同访问组不改变顺序。

### 13.3 super 与构造次序

显式 super 构造在函数体中保留 Super CallExpr，前端保证所需位置和参数合法；中端识别它，在规定基类构造阶段执行一次，之后不再在普通 body 遍历中重复执行。

无显式构造而需生成默认构造时，前端登记 Synthesized FunctionDecl，完成基类无参构造选择和合法性检查。中端不做第二次重载选择。

### 13.4 对象布局

前端仅给成员顺序、基类和方法关系。中端计算对象大小与对齐、基类子对象、字段偏移、唯一 vptr 和虚表。构造阶段的动态分派规则需在对象 lowering 设计中统一，AST 不保存具体槽位。

## 14. 借用事实与跨函数摘要

### 14.1 BorrowFact

| 字段 | 含义 |
|---|---|
| origin | LocalSlot、ParameterSlot、ParameterBorrow、StaticStorage、HeapInterior、View |
| root_declaration | 存储根声明，可为空但不能代替必要 owner |
| owner_value | 已求值的 owner 表达式结果，内部指针/视图必须保留其可达性 |
| use_region | 该事实覆盖的使用区域，不是万能的生存期证明 |
| dependencies | 引用其他来源事实，表示依赖或保守的多来源集合 |
| lifetime_check | ProvenStatic：静态检查已证明；RequiresRuntimeValidation：必须动态验证 |

ProvenStatic 的 Static 指“静态证明”，不指存储一定属于静态区。owner_value 是语义引用，不重新求值。别名合流时可以通过 dependencies 表达多个可能来源，依赖图不能有无法解释的自循环。

### 14.2 形参传入借用

函数体内的别名形参指向外部存储，不能把它误标为该形参本地槽位。BorrowOriginKind.ParameterSlot 在本契约专指普通按值形参的本地存储；别名形参使用新增的 ParameterBorrow，来源是调用者绑定对象。

这一区分防止把“返回按值参数槽位的引用”和“返回引用参数所指对象”当成同一种合法返回。

### 14.3 FunctionSemanticSummary

固定参数的 parameter_effects 按 parameters 的 0-based 序号列出；每个固定参数最多一项，未列项按最保守的合法效果处理，不能据此删除调用。普通实现应明确列齐。InitializeOnNormalReturn 和 InitializeOnTrueReturn 必须分别保留；后者只对 Bool/Value 结果的已批准接口有效，不能沿所有正常返回边传播初始化事实。

returned_borrow_parameters 说明借用结果可能来自哪些 Alias 形参；返回 self 使用 may_return_self_borrow；静态和堆来源各有标志。调用点把这些来源替换成实际实参/receiver 的 BorrowFact。

heap 来源标志本身不足以保持 GC 根：还需要结果调用节点 BorrowFact 中的 owner 或已约定可恢复 owner 的运行时借用表示。缺失时不能交付为可生成裸地址的合法借用。

### 14.4 动态校验

RequiresRuntimeValidation 只在运行时契约已经提供生存期标识/验证机制时接受。没有该机制就报告未支持功能，不把它当 ProvenStatic，也不能认为非移动 GC 自动解决栈借用或内部指针的存活。

### 14.5 临时与 async 的交叉

调用期只读临时值在异步调用立即返回任务句柄后会结束调用期生存期。若任务仍需要该来源，前端必须记录来源及使用范围，中端/运行时必须提供符合引用安全要求的保存或存活验证机制；不能直接把临时槽位裸地址保存到暂停帧后继续访问。

这由 Runtime ABI v1 的自有临时副本、来源链和任务帧协议处理，不是“async 或 &T const 尚未成为合法语言功能”。缺少协议时按明确的实现能力限制报告；若规范对某种逃逸的合法性本身不足以唯一判定，才单独登记规范疑点。

## 15. async、await 与 yield

### 15.1 高层信息

前端给出 execution、TaskType/StreamType、AwaitExpr/YieldStmt、任务所属 Block scope 以及已经检查合法的引用来源。中端确定暂停点、帧字段、恢复函数、调度器调用与 GC 根。

### 15.2 task_owner 与流

Async 调用创建任务，task_owner 指最近源码词法 Block。Generator 创建惰性流，不使用任务登记的 task_owner；流归属仍由变量/表达式 scope 和流放弃规则决定。FullExpression scope 不能成为结构化任务所有者。

### 15.3 AwaitExpr

task 是 TaskType Value；结果类型为 TaskType.result。结果 void 则 Category.Void，不能 let 绑定；普通结果为 Value。同一句柄多次 await 合法，中端不能把第二次 await 当成第二次执行任务。

若前端依据规范确认某异步结果为显式借用，TaskType 保留生产函数身份，通过其 ResultSpec.mode 确定 Await 的 Borrow 类别，并携带调用点实例化的借用事实；不能将它默改为 Value。借用结果的任务帧保存、重复 await 和 owner 保持已由 [Runtime ABI v1](runtime-abi-v1.md) 定义并实现中端调用，生产 Runtime 仍需联合验收。生成器元素若具有借用语义，同样按生产函数结果模式保留来源，不在本稿擅自新增禁止条款。

### 15.4 离开块

正常尾表达式、return、break、continue 跨出任务所属块时，中端插入等待该块任务的路径；表达式结果先求值并保持，再执行离开块的等待。trap 立即终止，不插入等待或栈展开。

流耗尽、break、流句柄覆盖和丢弃的行为由中端按照高层语义生成。AST 保留句柄类型和赋值/退出节点，不能在适配时把流句柄当成普通无资源标量而丢掉来源。

## 16. 规范化、输入校验与错误分类

### 16.1 前端适配器允许做的规范化

| 源码情况 | 交接形式 |
|---|---|
| 类型别名 | 展开规范 TypeId，保留 TypeAliasDecl |
| 混合数值操作 | 先合法检查，再插入 ConvertExpr |
| 普通变量用于数值 | DeclRef + Read |
| 引用实参 | 必要时物化临时，再 BindReference |
| range 缺省实参 | 补齐三个 Int 表达式 |
| elseif | else_branch 直接引用嵌套 If，不合成额外块 |
| return none | 无值 ReturnStmt |
| 静态字段限定访问 | 指向该字段 DeclId 的 DeclRef |
| length 属性/方法 | 统一 builtin Call |
| 默认构造 | Synthesized FunctionDecl，完成基类调用选择 |
| 多维嵌套数组字面量 | 校验矩形形状后展平为一个 FixedArrayType，不产生数组元素类型 |
| let v = string切片 / let &v = string切片 | 保留只读 Alias 与视图 Borrow/owner，不当普通 string 深拷贝 |
| bool 成功才写入的库调用 | InitializeOnTrueReturn；前端仅在成功路径更新初始化事实 |

前端不展开溢出检查、不算字节地址、不生成虚表、不将 async 变状态机、不生成 LLVM phi。

### 16.2 中端入口校验顺序

1. 版本、基线、资源限制和支持特性。
2. FileId/ModuleId/ScopeId/TypeId/DeclId/ExprId/StmtId/BorrowId 范围。
3. NodeId 唯一、源位置有效，scope 父链无环。
4. 声明类型、所有者、参数、成员、函数体和模块归属一致。
5. 求值子树无环，函数体/分支体/循环体实际为 BlockExpr；If.else_branch 额外允许嵌套 IfExpr。
6. ExprInfo 与节点 payload 的类型、类别、权限一致；char 值域/源码字面量规则分开校验；ArrayParameterType 不作为普通可声明存储类型逃出形参位置。
7. Read/Convert/Bind/Assign 的输入输出满足对应规则。
8. 实参、receiver、调用类别、结果模式、builtin 和参数效果合法；条件初始化效果要求 Bool/Value 返回；Generator.result_type_explicit=true；ProcessExit 无正常完成路径。
9. 分支结果、循环变量、return/break/continue/yield 目标正确。
10. 借用事实完整、owner 可用、动态验证能力匹配。
11. SemanticChecks 全真且 pending_decisions 为空，才进入正式 lowering。

入口校验不是重新实现整个前端：不重做名字查找、重载选择或完整数据流生存期证明。SemanticChecks 是生产方声明，不是密码学证明，中端仍拒绝结构明显自相矛盾的输入。

### 16.3 诊断区分

| 类别 | 示例 | 处理 |
|---|---|---|
| 前端源码诊断 | 未声明名字、非法重载、返回局部引用 | 前端拒绝，不交成功包 |
| AST 契约错误 | ExprId 越界、Call 指向变量、缺 Read | 中端报告接口错误与节点/源位置 |
| 功能尚未支持 | 实现尚未覆盖的合法功能（不得用该类诊断伪装规范缺陷） | 报告支持范围，不归咎合法源码 |
| 未决规范/接口 | range 内部推进、实际输入中仍未裁决的协议问题 | 区分 SpecificationQuestion 与 InterfaceDesign，保留来源和影响；不把已定的裸数组/char/切片重新标为语言未定 |
| 运行时失败 | 非常量除零、数组越界 | lowering 为检查及 trap |

建议接口错误使用独立 `NVC-AST-*` 编号，避免与 Nova 用户源码诊断混淆。实现诊断使用公共模块登记的 lowering_* 稳定 ID；它们不是规范已有编号。源程序的 NOVA-E/NOVA-R 语义码遵循合并版，不能用第五章建议的 E1001/E2001 等表静默覆盖；对具体标准库不冲突的错误通路保留其契约。

### 16.4 不支持特性的隔离

pending_decisions 当前按整个 TranslationUnit 拒绝；如果希望无关模块仍编译，应在调用中端前拆分交接包。不能在中端悄悄跳过有问题的函数并宣称整个模块成功。

## 17. 完整交接样例

以下树是逻辑展示，箭头表示 ID 引用，不是要求 JSON 交接。未列出的 Access/SourceSpan 等公共字段仍需按契约填写。

### 17.1 变量读取与数值提升

```nova
function promote(x: int) -> float {
    let y: float = x + 1.5;
    return y;
}
```

```text
Function promote result=Float/Value
  Parameter x type=Int binding=Value
  Block
    DeclStmt → Local y type=Float
      initializer = Binary Add type=Float category=Value
        Convert IntToFloat origin=Implicit type=Float
          Read type=Int
            DeclRef → x category=Place
        FloatLiteral bits(binary64 1.5)
    Return function=promote
      Read type=Float
        DeclRef → y category=Place
    tail = absent
```

中端看到的是已经同型的浮点加法，不重新决定 int 是否提升。

### 17.2 多目标交换

```nova
function swap(a: &int, b: &int) -> void {
    a, b = b, a;
}
```

```text
Function swap result=Void/Value
  Parameter a type=Int binding=MutableAlias
  Parameter b type=Int binding=MutableAlias
  Block
    ExprStmt
      MultiAssign type=Void category=Void
        targets = [DeclRef(a):Place, DeclRef(b):Place]
        values  = [Read(DeclRef(b)):Int, Read(DeclRef(a)):Int]
    tail = absent
```

a/b 的 DeclRef 指向调用者位置，不是新的指针槽位；两个 RHS 都读完再写，a 与 b 指向同一地址也合法。

### 17.3 输出参数初始化

```nova
function main() -> int {
    let n: int;
    input(n);
    return n;
}
```

```text
Local n initializer=absent
Call builtin=Input dispatch=Builtin
  argument[0]
    expression = BindReference MutableAlias
      DeclRef(n):Place
    binding = MutableAlias
    effect = InitializeOnNormalReturn
Return
  Read(DeclRef(n)):Int
```

input 实参没有 Read(n)。前端基于原语保证证明 return n 已初始化；中端不擅自将 n 初始化为 0。

### 17.4 有值 if 与尾表达式

```nova
function choose(ok: bool) -> int {
    let x = if ok { 1 } else { 2 };
    return x;
}
```

```text
Local x initializer=If type=Int category=Value
  condition = Read(DeclRef(ok)):Bool
  then = Block statements=[] tail=IntLiteral(1)
  else = Block statements=[] tail=IntLiteral(2)
```

两个 Block 的 tail 才提供值，中端创建 CFG 和 phi。若其中一个分支 return，它不贡献 phi 输入；若某分支写成 `1;`，就不再提供 Int 块值。

### 17.5 数组元素交换

```nova
function exchange(a: &array[int | 4], i: int, j: int) -> void {
    a[i], a[j] = a[j], a[i];
}
```

```text
Type A = FixedArray(element=Int, dimensions=[4])
targets = [Index(Read(DeclRef(a)), [Read(i)]):Place,
           Index(Read(DeclRef(a)), [Read(j)]):Place]
values  = [Read(Index(Read(DeclRef(a)), [Read(j)])):Int,
           Read(Index(Read(DeclRef(a)), [Read(i)])):Int]
```

示例使用定长数组类型。也可在规范允许的省长度形参位置写 &array[int]；裸 &array 则已明确不能索引或迭代。每个 Index 是独立源码求值；同一索引写在两处不能只求一次。目标边界检查必须在 RHS/写回之前按规定顺序发生。

### 17.6 临时字符串绑定只读调用参数

```nova
function show(s: &string const) -> void { println(s); }
```

同步 `show("hello")` 的实参逻辑形态：

```text
Call show scope=C
  argument
    binding=CallReadOnlyAlias effect=Read
    BindReference CallReadOnlyAlias type=String category=Borrow
      MaterializeTemporary lifetime_scope=C category=Place
        StringLiteral("hello") category=Value
```

字面量字节可以有静态存储，但物化的字符串句柄槽位仍是调用期临时，二者生存期不能混为一谈。

### 17.7 虚调用与 super

```text
Call callee=Base::speak dispatch=Virtual
  receiver=Read(DeclRef(obj)):Base
  arguments=[]

Call callee=Base::speak dispatch=Super
  receiver=Read(DeclRef(self)):Derived
  arguments=[]
```

前者中端生成虚表查询，后者直接调用已选基类函数；都不包含前端计算的 slot 或字节偏移。

### 17.8 异步与退出等待

```nova
async function work() -> int { return 7; }
async function main() -> int {
    let t = work();
    let v = await t;
    return v;
}
```

```text
Block scope=B
  DeclStmt t : TaskType(work, Int)
    initializer=Call(work, execution=Async, task_owner=B)
  DeclStmt v : Int
    initializer=Await(Read(DeclRef(t)))
  Return(Read(DeclRef(v)))
```

AST 中不出现状态号。中端负责任务登记、结果获取、暂停恢复以及离开 B 时仍未完成任务的等待；已经 await 完成的任务不能重复执行。

### 17.9 字节值与再次切片

```nova
function byte_value() -> int {
    let s = "é";
    let v = s[0:2];
    let &w = v[1:2];
    return int(w[0]);
}
```

```text
Local s : String, binding=Value
  initializer=StringLiteral UTF-8 bytes [0xC3,0xA9]
Local v : String, binding=ReadOnlyAlias
  initializer=StringSlice(Read(s),0,2):Borrow, owner=s-buffer
Local w : String, binding=ReadOnlyAlias
  initializer=StringSlice(DeclRef(v),1,2):Borrow, depends-on=v, owner=s-buffer
Return
  Convert CharToInt
    Read(Index(DeclRef(w),[0])):Char
```

结果为 169。字符串中的非 ASCII 字节合法，源码 char 字面量的 ASCII 限制不适用于从字符串取得的 Char 值。v 和 w 都不产生独立缓冲区；任何转发仍保留 owner 约束。

### 17.10 两种省略数组形参

```nova
function count(a: const &array) -> int {
    return a.length();
}
function first(a: const &array[int]) -> int {
    return a[0];
}
```

```text
count.parameter a
  type=ArrayParameterType(element=absent), binding=ReadOnlyAlias
  body uses ArrayLength(Read(a)):Int
first.parameter a
  type=ArrayParameterType(element=Int), binding=ReadOnlyAlias
  body uses Read(Index(Read(a),[0])):Int
```

两者都是合法交接形状。若 count 的函数体改为 a[0] 或 for x in a，前端必须拒绝；不能假定裸数组的元素为 Int。first 的索引检查仍由中端生成。

### 17.11 标准库成功路径初始化

```nova
function read_or_zero() -> int {
    let n: int;
    if input_int(n) {
        return n;
    }
    return 0;
}
```

```text
Call input_int -> Bool/Value
  argument = BindReference(MutableAlias, DeclRef(n))
  binding = MutableAlias
  effect = InitializeOnTrueReturn
If condition = call-result
  then = Return(Read(n))  // frontend proves successful initialization here
Return(0)
```

本例使用第五章 §3.6 给出的已批准输入函数契约。失败路径不读取 n；如果改成忽略 bool 结果后直接 return n，前端不能据此证明 n 初始化成功。此规则不改变核心 input(n) 的 InitializeOnNormalReturn 约定。

## 18. 联合验收矩阵及未决事项

### 18.1 必须准备的联合样例

| 样例 | 前端输出验收点 | 中端消费验收点 |
|---|---|---|
| int/float 混合 | 明确 Convert 与类型 | 不二次提升，浮点结果正确 |
| 可写引用、调用只读引用 | Bind/Materialize/来源完整 | 地址与值不混淆 |
| input 未初始化输出 | 没有提前 Read，效果正确 | 正常写入后可读 |
| if 值、提前 return | tail、同型与 completion 正确 | phi 只含可达边 |
| and/or 含调用 | 保留子树与顺序 | 右侧正确短路 |
| 多目标赋值、重复地址 | 独立目标/右值列表 | 地址与值快照顺序正确 |
| while/range 嵌套跳转 | 目标 loop ID 与 scope | break/continue 跳对循环 |
| 多维数组 | 完整类型和索引 | 每维检查及布局正确 |
| 省长度与裸数组形参 | array[T]/array 形状及合法操作分级 | 不能凭空恢复元素类型或丢掉实际形状 |
| 构造和共享字段初值 | constructor、super、initializer_self | 字段初值只执行一次 |
| override 与 super | 静态方法身份和 dispatch | 虚/直接调用区分 |
| UTF-8/切片 | 字节值域、只读 Alias 和再次切片来源完整 | 0–255 值与视图坐标正确，不复制缓冲或误取槽位地址 |
| 条件输出库调用 | InitializeOnTrueReturn 及成功路径事实 | 失败不写、不能当普通 input 无条件初始化 |
| uni::exit | ProcessExit、Int 参数、NoNormalCompletion | 低 8 位退出且没有隐式等待或伪返回 |
| await/yield/离开块 | 任务、流类型与归属 | 暂停、恢复和退出等待正确 |

### 18.2 必须拒绝的非法交接包

ID 越界；重复 NodeId；scope 父链成环；表达式求值环；Call 指向变量；函数体非 Block；Read 输入为 Value；mutable Bind 输入只读；非 bool 条件；分支类型不匹配；实参缺转换；Break 指向 match；引用返回缺来源；异步任务缺 task_owner；源位置超文件范围；原生 async；未认可普通函数被标为 Initialize 输出接口；裸数组形参被索引/迭代；数组元素类型仍是数组；视图丢失 owner；NoneLiteral 作为普通 ExprStmt；Yield 作为表达式；生成器省略元素类型；条件初始化接口不是 Bool 返回。

这些属于契约测试，不用合法源码绕一圈才能构造。前中端各自可以手工构建小 AST，独立开发。

### 18.3 规范疑点与接口待设计事项

| 编号 | 类别 | 问题及来源 | 本稿处理 |
|---|---|---|---|
| P01 | InterfaceDesign | 省长度数组的实际维度及句柄传输，§3.5/§9.1 | 三种形参合法性已定；运行时形状、布局与传输已由 Runtime ABI v1 定义；裸数组仍不能索引/遍历 |
| P02 | InterfaceDesign | String 视图描述符/跨调用 ABI，§4.10 S-38 | 绑定、再索引、再切片已定；保存 Borrow/owner，描述符和借用 cell 由 Runtime ABI v1 定义，生产 Runtime 需联合验收 |
| P03 | SpecificationQuestion | range 末次内部推进超 i32 的语义，§5.4 | 保留参数和求值规则，不擅定额外 trap 或回绕 |
| P04 | SpecificationQuestion | 表达式数组字面量与静态存储条款的关系，§1.5/§2.2/§9.1 | 不改数组句柄赋值及矩形形状，不擅定可写字面量共享与动态初始化策略 |
| P05 | InterfaceDesign | 挂起期间参数借用/借用结果的 owner 保持，§7/§12 | 来源与结果模式不能丢失，任务帧、cell 来源链和动态失效协议见 Runtime ABI v1；无证明的逃逸仍按语言拒绝 |
| P06 | SpecificationQuestion | binary64/i32 与 §3.6 中 2^24 失精文字不一致 | Convert.IntToFloat 保留；不擅改浮点为 binary32，不把矛盾文字当作自动生成失精警告的充分依据 |
| P07 | SpecificationQuestion | 数组类型参数影响重载，但 §11.6 只用 a 编码数组 | 保留完整语义类型与 DeclId；跨模块符号冲突解决规则需在 ABI 设计中明确，不擅改签名 |
| P08 | InterfaceDesign | 第五章保留运行时符号、trap 134 与诊断输出次序，合并版 §13/附录 C及第 1 章 | 已采用 __nova_trap 桥接和134退出约定，消息保留 NOVA-R 码与完整位置；无清理规则不变 |

SpecificationQuestion 表示同一最高优先级规范仍不能唯一确定相关行为；InterfaceDesign 表示语义已定但具体跨阶段协议尚未设计。当前实现未支持某特性则是第三种情况，用能力诊断而不是新增 PendingDecision 伪装成规范缺陷。

PendingDecision 只登记影响本交接包的实际问题，并附节点与具体条款；不能因为存在这张全局设计清单就把所有标量程序标为不可交付。规范已定的 char 字节值域、数组形参分级、禁止数组元素为数组、string 视图合法操作和 yield 语句形态均不再进入该表。

对象/描述符布局、vptr 构造切换及运行时符号现见 Runtime ABI v1；GC 算法由 Runtime 实现，不写成前端必须预先计算的字段。只有具体输入确实缺少生成正确 IR 所需的协议时，才阻塞对应交接包。

## 19. 完整 C++17 数据结构

下面是完整、无外部项目依赖的头文件内容。正文中每种节点的类型与约束同样适用；结构体可构造不代表所有字段组合都合法。枚举默认值不是合法性证明，生产方必须显式填完字段，中端必须校验。

<!-- AST_SCHEMA_BEGIN -->
```cpp
// Standalone design schema embedded in the single-file AST contract.
// Review draft; no compiler implementation or LLVM dependency.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace nova::ast::v1 {

template <class Tag> struct Id { std::uint32_t value; };
using NodeId = Id<struct NodeTag>;
using ExprId = Id<struct ExprTag>;
using StmtId = Id<struct StmtTag>;
using DeclId = Id<struct DeclTag>;
using TypeId = Id<struct TypeTag>;
using ScopeId = Id<struct ScopeTag>;
using ModuleId = Id<struct ModuleTag>;
using FileId = Id<struct FileTag>;
using BorrowId = Id<struct BorrowTag>;

struct SourceSpan { FileId file; std::uint32_t begin, end; };
enum class SourceOrigin { Written, Synthesized };
struct NodeHeader {
  NodeId id;
  SourceSpan span;
  SourceOrigin origin;
};
struct SourceFile { std::string display_path, utf8_content; };
enum class ScopeKind { Package, Module, Function, Block, Iteration, FullExpression };
struct Scope {
  ScopeKind kind;
  std::optional<ScopeId> parent;
  ModuleId module;
};

// Semantic object types, independent of machine layout and LLVM IR types.
enum class BuiltinKind { Void, Bool, Char, Int, Float, String };
struct BuiltinType { BuiltinKind kind; };
struct ClassType { DeclId declaration; };
struct FixedArrayType { TypeId element; std::vector<std::uint64_t> dimensions; };
struct ArrayParameterType {
  std::optional<TypeId> element; // Present: array[T]; absent: erased array parameter.
};
struct TaskType { DeclId function; TypeId result; };
struct StreamType { DeclId function; TypeId element; };
using Type = std::variant<BuiltinType, ClassType, FixedArrayType,
  ArrayParameterType, TaskType, StreamType>;

enum class BindingMode { Value, MutableAlias, ReadOnlyAlias, CallReadOnlyAlias };
enum class ResultMode { Value, MutableBorrow, ReadOnlyBorrow };
struct ResultSpec { TypeId type; ResultMode mode; };
enum class Visibility { Public, Protected, Private };
enum class Storage { Parameter, Local, InstanceField, StaticField, GlobalConstant };
enum class ParameterRole { User, Self };
enum class ExecutionKind { Sync, Async, Generator };
enum class Linkage { Internal, Exported, ImportedNova, ImportedNative };
enum class BuiltinOperation {
  None, Input, Print, Println, Format, ArrayLength, StringLength, ProcessExit
};

struct VariableDecl {
  TypeId type;
  Storage storage;
  BindingMode binding;
  bool binding_readonly;
  bool object_readonly;
  ParameterRole parameter_role;
  std::optional<ExprId> initializer;
};
struct FunctionDecl {
  std::vector<DeclId> parameters;  // User parameters, source order.
  std::optional<DeclId> self_parameter;
  ResultSpec result;              // Generator element type; async result type.
  bool result_type_explicit;      // Required for generators; false for constructors.
  ExecutionKind execution;
  Linkage linkage;
  BuiltinOperation builtin;
  bool is_constructor;
  bool is_static;
  bool has_typed_variadic_tail;   // Reserved for approved builtins only.
  std::optional<DeclId> overrides;
  ScopeId function_scope;
  std::optional<ExprId> body;      // BlockExpr, absent for declarations/imports.
};
struct BaseClass { DeclId declaration; Visibility inheritance_access; };
struct ClassDecl {
  std::optional<DeclId> initializer_self; // Shared instance-field initializer context.
  std::optional<BaseClass> base;
  std::vector<DeclId> members;     // Source declaration order, across access groups.
};
struct TypeAliasDecl { TypeId canonical_type; };
using DeclPayload = std::variant<VariableDecl, FunctionDecl, ClassDecl, TypeAliasDecl>;
struct Decl {
  NodeHeader node;
  std::string name;
  ModuleId module;
  ScopeId scope;
  std::optional<DeclId> owner_class;
  Visibility visibility;
  DeclPayload payload;
};

enum class Category { Value, Place, Borrow, Void };
enum class Completion { MayComplete, NoNormalCompletion };
struct Access {
  bool may_read;
  bool may_write_place;
  bool may_mutate_object;
};
struct ExprInfo {
  TypeId type;                    // Referent object type for Place/Borrow.
  Category category;
  Access access;
  Completion completion;
  std::optional<BorrowId> borrow;
};

struct BoolLiteral { bool value; };
struct CharLiteral { std::uint8_t value; };
struct IntLiteral { std::int32_t value; };
struct FloatLiteral { std::uint64_t binary64_bits; };
struct StringLiteral { std::string utf8_bytes; };
struct NoneLiteral {};
struct ArrayLiteral { std::vector<ExprId> elements; }; // Flat row-major elements.
struct DeclRefExpr { DeclId declaration; };
struct ReadExpr { ExprId place; }; // Semantic lvalue-to-rvalue, not an IR load.
enum class UnaryOp { Plus, Negate, Not };
struct UnaryExpr { UnaryOp op; ExprId operand; };
enum class BinaryOp {
  Add, Subtract, Multiply, Divide, Remainder,
  Less, Greater, LessEqual, GreaterEqual, Equal, NotEqual, And, Or, Xor
};
struct BinaryExpr { BinaryOp op; ExprId left, right; };
enum class ConversionKind { CharToInt, IntToFloat, FloatToInt, IntToChar, DerivedToBase };
enum class ConversionOrigin { Explicit, Implicit };
struct ConvertExpr {
  ConversionKind kind;
  ConversionOrigin origin;
  ExprId operand;                 // Destination type is ExprInfo::type.
};
struct MaterializeTemporaryExpr { ExprId value; ScopeId lifetime_scope; };
struct BindReferenceExpr { ExprId place; BindingMode mode; };
struct AssignExpr { ExprId target, value; };
struct MultiAssignExpr { std::vector<ExprId> targets, values; };
enum class ParameterEffectKind {
  None, Read, Write, ReadWrite,
  InitializeOnNormalReturn, InitializeOnTrueReturn
};
struct CallArgument {
  ExprId expression;
  BindingMode binding;
  ParameterEffectKind effect;
};
enum class DispatchKind { Direct, Virtual, Super, Builtin };
struct CallExpr {
  DeclId callee;                  // Exact resolved FunctionDecl; no vtable offset.
  DispatchKind dispatch;
  ScopeId call_scope;             // Bounds call-only temporaries and borrows.
  std::optional<ExprId> receiver;
  ParameterEffectKind receiver_effect;
  std::vector<CallArgument> arguments;
  std::optional<ScopeId> task_owner;
};
struct ConstructExpr {
  DeclId class_decl, constructor;
  ScopeId call_scope;
  std::vector<CallArgument> arguments;
};
struct FieldExpr { ExprId object; DeclId field; };
struct IndexExpr { ExprId object; std::vector<ExprId> indices; };
struct StringSliceExpr { ExprId string, begin, end; };
struct BlockExpr {
  ScopeId scope;
  std::vector<StmtId> statements;
  std::optional<ExprId> tail;
};
struct IfExpr {
  ExprId condition, then_block;
  std::optional<ExprId> else_branch; // BlockExpr or nested IfExpr for elseif.
};
struct ValuePattern { ExprId value; };
struct PredicatePattern { ExprId condition; };
struct MatchArm {
  SourceSpan span;
  std::variant<ValuePattern, PredicatePattern> pattern;
  ExprId body;                    // BlockExpr.
};
struct MatchExpr {
  ExprId subject;
  std::vector<MatchArm> arms;
  std::optional<ExprId> else_block;
};
struct AwaitExpr { ExprId task; };
using ExprPayload = std::variant<
  BoolLiteral, CharLiteral, IntLiteral, FloatLiteral, StringLiteral, NoneLiteral,
  ArrayLiteral, DeclRefExpr, ReadExpr, UnaryExpr, BinaryExpr, ConvertExpr,
  MaterializeTemporaryExpr, BindReferenceExpr, AssignExpr, MultiAssignExpr,
  CallExpr, ConstructExpr, FieldExpr, IndexExpr, StringSliceExpr,
  BlockExpr, IfExpr, MatchExpr, AwaitExpr>;
struct Expr { NodeHeader node; ExprInfo info; ExprPayload payload; };

struct ExprStmt { ExprId expression; };
struct DeclStmt { DeclId declaration; };
struct WhileStmt { ExprId condition, body; };
struct ForRangeStmt {
  DeclId variable;                // Readonly value binding, visible in body.
  ScopeId iteration_scope;
  ExprId start, stop, step;       // Defaults materialized as synthetic literals.
  ExprId body;
};
enum class IterableKind { Array, String, StringSlice, Stream };
struct ForEachStmt {
  DeclId variable;
  ScopeId iteration_scope;
  IterableKind kind;
  ExprId iterable, body;
};
struct ReturnStmt { DeclId function; std::optional<ExprId> value; };
struct BreakStmt { StmtId loop; };
struct ContinueStmt { StmtId loop; };
struct YieldStmt { DeclId function; ExprId value; };
using StmtPayload = std::variant<ExprStmt, DeclStmt, WhileStmt, ForRangeStmt,
  ForEachStmt, ReturnStmt, BreakStmt, ContinueStmt, YieldStmt>;
struct Stmt { NodeHeader node; StmtPayload payload; };

enum class BorrowOriginKind {
  LocalSlot, ParameterSlot, ParameterBorrow, StaticStorage, HeapInterior, View
};
enum class LifetimeCheck { ProvenStatic, RequiresRuntimeValidation };
struct BorrowFact {
  BorrowOriginKind origin;
  std::optional<DeclId> root_declaration;
  std::optional<ExprId> owner_value; // Already-evaluated owner, never reevaluated.
  ScopeId use_region;
  std::vector<BorrowId> dependencies;
  LifetimeCheck lifetime_check;
};
struct ParameterEffect { std::uint32_t parameter_index; ParameterEffectKind kind; };
struct FunctionSemanticSummary {
  DeclId function;
  std::vector<ParameterEffect> parameter_effects;
  ParameterEffectKind receiver_effect;
  std::vector<std::uint32_t> returned_borrow_parameters;
  bool may_return_self_borrow;
  bool may_return_static_borrow;
  bool may_return_heap_borrow;
};
struct Import { ModuleId module; SourceSpan span; };
struct Module {
  std::string package_name, module_name;
  ScopeId scope;
  std::vector<Import> imports;
  std::vector<DeclId> declarations;
};
struct SemanticChecks {
  bool names_and_types;
  bool overloads_and_access;
  bool definite_initialization;
  bool static_borrow_lifetimes;
  bool control_flow_and_returns;
  bool async_usage;
};
enum class OpenIssue {
  ArrayShapeProtocol, StringViewABI, RangeAdvanceOverflow, ArrayLiteralStorage,
  AsyncBorrowLifetime, Binary64PrecisionText, ArrayOverloadMangling, RuntimeBoundary
};
enum class PendingDecisionKind { SpecificationQuestion, InterfaceDesign };
struct PendingDecision {
  OpenIssue issue;
  PendingDecisionKind kind;
  NodeId node;
  std::string spec_reference;
  std::string detail;
};
struct ContractVersion { std::uint16_t major, minor; };
struct TranslationUnit {
  ContractVersion contract_version; // This document defines 1.0.
  std::string semantic_baseline;    // Project-assigned revision, not a file path.
  SemanticChecks checks;
  std::vector<SourceFile> files;
  std::vector<Scope> scopes;
  std::vector<Type> types;
  std::vector<Decl> declarations;
  std::vector<Expr> expressions;
  std::vector<Stmt> statements;
  std::vector<BorrowFact> borrows;
  std::vector<FunctionSemanticSummary> function_summaries;
  std::vector<Module> modules;
  std::vector<ModuleId> primary_modules;
  std::vector<PendingDecision> pending_decisions;
};

} // namespace nova::ast::v1
```
<!-- AST_SCHEMA_END -->

### 19.1 入口与输出约定

中端的概念入口为 `lower(const TranslationUnit&, const LoweringOptions&)`。LoweringOptions 包含目标配置、支持特性和运行时 ABI 版本，属于中端接口；不要求前端往 AST 中写机器布局。

失败返回诊断列表，不输出半合法模块冒充成功；成功返回中端独立拥有的 IR 模块。当前主管线使用公共诊断模块的 Result/Failure，前后端可通过适配器接入，不要求其内部更换错误类型。

### 19.2 本稿的验证范围

数据结构可以单独提取为头文件并进行 C++17 语法检查；这只能验证 C++ 定义自洽，不能替代 AST 合法性检查、语言实现或前中端联合验收。后续实施时必须补充第 18 节的正反样例。
