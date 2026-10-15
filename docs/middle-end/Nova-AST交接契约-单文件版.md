# Nova 前端—中端 AST 交接契约

**版本：v1，第二轮评审稿。状态：接口设计，尚未联合冻结。**

本文是完整、独立的交接设计文件：职责、节点、字段、语义约束、C++ 数据结构、样例、校验与未决问题均在本文件内。阅读或实现接口不需要打开其他设计文件。附录中的 C++ 代码是本稿的数据结构定义；正文是字段和组合合法性的约束，二者共同构成契约。

本稿替代先前分开的 `ast-contract.md` 与 `typed-ast-v1.hpp` 作为后续评审基线；旧文件暂保留追溯，不是另一套并行接口。当前尚无正式发布版本，不能将“v1”解释为双方已签字冻结。

项目约束：项目为 C++；中端自行实现，不引入或链接 LLVM 源码；IR 尽量遵循 LLVM IR；中端承担 Nova 语义 lowering；语言设计以《Nova语言规范-合并版.md》为基线。本文仅设计前中端边界，不实现前端、后端或运行时。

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
| FixedArrayType | element、dimensions | 元素可存储，维度非空且各维正整数 |
| TaskType | function、result | function 为 Async；result 与其结果类型一致 |
| StreamType | function、element | function 为 Generator；element 非 void |

没有 LLVM i32/ptr、未知类型、错误类型、源语言指针类型或函数值类型。中端的内部 i64 和其他机器类型不属于本表。

### 4.2 规范化和类型相等

- 同一种内置类型在一个交接包中驻留一次。
- 类类型按 ClassDecl 身份区分，不按字段结构比较。
- 定长数组按规范元素 TypeId 和全部维度区分；`array[int|2,3]` 不等于 `array[int|6]`。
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

ResultSpec.mode 为 Value、MutableBorrow 或 ReadOnlyBorrow。class/array/string 的普通句柄返回仍是 Value；显式返回别名才是 Borrow 模式，不能将二者合并。

三种引用形状不因可写性和临时绑定差异形成不同重载；Value 与 Alias 是否属于不同参数类型按语言规范的引用类型规则检查。物理参数是否用指针传输由中端 ABI 层决定。

### 4.4 数组限制

维度先保存 uint64_t 正整数，不说明目标能分配这么大的对象；元素总数、字节数和 length() 的 i32 可表示性应在目标与语言边界分别检查。乘积不能在宿主语言中静默溢出。

裸 `&array` 目前缺少元素类型，是语言裁决问题。不得用 Void 或随意填 Int 冒充已解析类型。本文先给可确定类型的数组建立契约，未定数组接口按第 18 节拒绝正式 lowering。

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
| initializer | 普通值初始化是 Value；别名初始化是 BindReference 的 Borrow；允许无初始化的本地槽位 |

Alias 的 DeclRef 表示“被引用位置”，其写权限由别名模式决定；不能因 binding_readonly=true 禁止通过可写别名修改被引用对象。

形参 initializer 为空，不支持默认参数。循环变量 storage=Local、binding=Value、binding_readonly=true，initializer 为空，由循环节点定义每轮初值。

InstanceField 的声明初值可为空：值字段按语言规则由中端清零，类类型字段由前端验证全部构造路径初始化。StaticField 初值必须满足语言的常量规则。GlobalConstant 不允许可变包级 let。

### 5.3 FunctionDecl

| 字段 | 含义与约束 |
|---|---|
| parameters | 用户形参 DeclId，保持源码顺序，全部指向 Parameter |
| self_parameter | 非静态实例方法和构造函数的合成 self；普通/静态函数为空 |
| result | 确定结果类型及返回模式；异步为最终结果，生成器为元素类型 |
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
| borrow | 对存活要求有关的来源事实；Borrow 必填，Place 按存储来源提供 |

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
| CharLiteral | uint8_t value；Char/Value | 按当前基线为 0..127 |
| IntLiteral | int32_t value；Int/Value | 前端已验证范围 |
| FloatLiteral | uint64_t binary64_bits；Float/Value | 不用十进制字符串或宿主打印结果传值 |
| StringLiteral | utf8_bytes；String/Value | 已解码转义，允许嵌入零字节，长度取字节数 |
| NoneLiteral | 无；Void/Void | 不能绑定普通变量、传普通实参或参与算术 |
| ArrayLiteral | elements；确定数组类型/Value | 元素为共同目标类型的 Value，按行主序求值 |

`-2147483648` 可由前端规范为一个合法负 IntLiteral；不允许先构造超范围的正 i32 字面量再寄希望于 Unary Negate 修正。

ArrayLiteral 的高层表达式元素保持从左到右顺序；形状校验和必要元素转换已完成。只展平同一数组的 dimensions；若元素本身是独立数组句柄，保留对应子 ArrayLiteral，不将其误并入外层维度。动态内容字面量与基线中“字面量静态存储”的关系还需裁决，不能擅自宣布所有数组字面量共享同一可写对象。

### 7.2 DeclRefExpr

字段 declaration 指向 VariableDecl。普通变量、参数、字段的静态直接引用、常量或别名都已经绑定到唯一声明。实例字段通常使用 FieldExpr，而不是缺 receiver 的 DeclRefExpr。

结果为 Place；别名变量直接表示被引用位置。函数和类不能被 DeclRefExpr 当作普通值，函数调用和构造使用独立节点。

### 7.3 ReadExpr

字段 place 必须为相同对象类型的 Place/Borrow 且允许读取；结果为 Value。标量复制数值，class/array/string 复制句柄，不隐式深拷贝。

Read 是语义上的取值，不保证最后生成一条 load：中端可以从 SSA 环境得到值，也可以使用地址读取。全局常量读取可后续折叠。

### 7.4 ConvertExpr

| kind | 输入→输出 | 允许来源 |
|---|---|---|
| CharToInt | Char→Int | 显式；或允许提升的赋值/实参语境 |
| IntToFloat | Int→Float | 显式或隐式 |
| FloatToInt | Float→Int | 显式，动态失败需 trap |
| IntToChar | Int→Char | 显式，范围失败需 trap |
| DerivedToBase | 派生 Class→基 Class | 基线允许的隐式上转 |

operand 是 Value；目标类型来自外层 ExprInfo.type。origin 记录 Explicit/Implicit。float→char 组合为两个转换；同型转换消去即可，无需 Identity 节点。没有 bool 数值转换、任意类强转或显式向下转换。

char 在算术与比较语境不能由适配器偷偷插入隐式提升绕过规范；前端先按语境判断合法性，再记录转换。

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
| Less/Greater/LessEqual/GreaterEqual | 同型 Int/Float | Bool Value |
| Equal/NotEqual | 规范允许的同型数值、bool、string、类/数组 | Bool Value |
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
| effect | None、Read、Write、ReadWrite、InitializeOnNormalReturn |

普通固定实参的 binding 必须与形参一致，effect 与函数语义摘要一致或更精确的已验证调用事实一致。Value 实参的 effect 为 Read；它不承诺 callee 不通过复制的句柄修改对象。

Alias 实参 expression 必须是 BindReferenceExpr，绑定模式匹配。Write 是写权限/效果说明，不自动证明未初始化变量已写；只有已认可 InitializeOnNormalReturn 才能作为前端确定性初始化的依据。

可变尾参也逐项提供 binding/effect，这解决 `input(a,b,...)` 等尾参没有固定 ParameterDecl 的问题。尾参签名与输出规则必须由受信 builtin 接口规定，前端不能任意把普通调用标成初始化原语。

### 9.3 分派方式

- Direct：普通函数、静态方法、private 成员等确定目标调用。
- Virtual：callee 是静态查找选定的方法声明，动态实现由对象与中端虚表决定。
- Super：指定基类实现直接调用；构造中的显式 super 也用此标记。
- Builtin：callee.builtin 非 None，按原语身份处理，不按函数名字符串判断。

是否异步由 FunctionDecl.execution 单独决定。例如虚异步成员仍是 Virtual，只是产生 Task。

### 9.4 receiver 与原语效果

普通 receiver 是已 Read 的类对象 Value；字符串初始化原语 Format 的 receiver 可以是未初始化字符串 Place，不能提前 Read。

receiver_effect 单独描述 None/Read/Write/ReadWrite/InitializeOnNormalReturn，避免把 self 塞入用户参数序号；无 receiver 时必须为 None，有 receiver 时与 FunctionSemanticSummary.receiver_effect 一致。Format 对已初始化空串与未初始化槽位的合法性由前端按基线检查；运行时处理与具体签名另定。

### 9.5 返回类别

Sync + ResultMode.Value：普通结果为 Value，void 则为 Void。Sync + Borrow 返回：结果为 Borrow，必须带调用点实例化的来源事实。Async：结果为 TaskType/Value。Generator：结果为 StreamType/Value。

普通对象句柄返回不能误标为显式引用返回；返回句柄不需要让局部句柄槽位活到调用者使用完。

### 9.6 原生调用

ImportedNative 声明提供相同语义类型和参数约定，但不能 async。原生 ABI 的具体签名映射由中端 ABI 层另定。不能凭“const 参数”推断原生函数无副作用、无分配、不阻塞或不 trap。

## 10. 字段、数组与字符串

### 10.1 FieldExpr

object 是类对象句柄 Value；field 指向可访问的 InstanceField。结果为字段类型 Place，借用事实保留 object owner，读写权限结合 receiver 与字段声明决定。

静态字段通过已解析 DeclRefExpr 表示，不给 FieldExpr 虚构 receiver。字段按身份访问，不能只给一个字段名字让中端沿基类重新查找。

### 10.2 IndexExpr

object 为 array/string 的 Value，indices 按书写顺序保存 Int Value。

- 定长数组：索引数量等于 dimensions 数量，每维单独检查，结果为元素 Place。
- string：恰好一个索引，结果为只读 Char Place，但 UTF-8 非 ASCII 字节冲突未解决，见第 18 节。
- 所有索引在节点中保留，不提前合成字节偏移，不生成 GEP。

对象先求值，再逐个求索引。中端不能用“最终线性偏移在缓冲内”替代逐维边界检查。

### 10.3 StringSliceExpr

string 是 String Value，begin/end 是 Int Value，依次求值。结果为 String/只读 Borrow，记录 owner 和视图依赖，不复制缓冲区。合法范围检查由中端生成。

返回的是新视图的语义借用，不能偷换成对原字符串变量槽位取地址。视图描述符存储位置和跨调用返回表示仍由语言裁决及运行时接口补齐；结构可先保存相关信息，但受影响程序不能宣称完整可 lowering。

### 10.4 length

`length` 属性与 `length()` 按合并版视为同一操作，规范化为指向 ArrayLength/StringLength builtin 的 CallExpr，receiver 为对象 Value，结果 Int。AST 无需另设“字段名 length”。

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

kind 为 Array、String、StringSlice、Stream；iterable 只求值一次；variable 是元素类型只读值绑定；body 为 BlockExpr。类元素复制句柄，不复制对象。

Stream 的取下一元素操作可能暂停，必须处于异步函数体；range/array/string 的普通迭代本身不是调度切换点。

### 12.5 ReturnStmt

function 指向当前函数；Value 返回时 value 为同型或已转换 Value；Borrow 返回时 value 为正确模式的 BindReference/Borrow；void return 无 value。`return none;` 规范为无 value，保留 return 的源位置。

非 void 函数每条可达退出路径合法性由前端检查。返回表达式必须在块退出隐式等待前求值并暂存，等待完成后再真正返回；中端不能把返回表达式拖到等待后求值而改变可观察结果。

### 12.6 BreakStmt / ContinueStmt

loop 指向当前函数内包围此节点的最近合法循环 StmtId；不允许指向 match、其他函数或不包围该节点的循环。前端完成解析；中端根据目标块生成相应退出/回边，并处理所跨块的隐式等待。

### 12.7 YieldStmt

function 为 Generator；value 为同型元素 Value，不能是 void。yield 在源码中的值为 none，本契约按语句形式交接；暂停、保存结果、恢复点由中端生成。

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

固定参数的 parameter_effects 按 parameters 的 0-based 序号列出；每个固定参数最多一项，未列项按最保守的合法效果处理，不能据此删除调用。普通实现应明确列齐。

returned_borrow_parameters 说明借用结果可能来自哪些 Alias 形参；返回 self 使用 may_return_self_borrow；静态和堆来源各有标志。调用点把这些来源替换成实际实参/receiver 的 BorrowFact。

heap 来源标志本身不足以保持 GC 根：还需要结果调用节点 BorrowFact 中的 owner 或已约定可恢复 owner 的运行时借用表示。缺失时不能交付为可生成裸地址的合法借用。

### 14.4 动态校验

RequiresRuntimeValidation 只在运行时契约已经提供生存期标识/验证机制时接受。没有该机制就报告未支持功能，不把它当 ProvenStatic，也不能认为非移动 GC 自动解决栈借用或内部指针的存活。

### 14.5 临时与 async 的交叉

调用期只读临时值在异步调用立即返回任务句柄后就会失效，因此异步/生成器不能把该裸借用留到暂停后继续使用。语言需明确拒绝、复制到任务帧或延长 owner 生存期中的哪一种；该选择未冻结前受影响调用标记 PendingDecision。

## 15. async、await 与 yield

### 15.1 高层信息

前端给出 execution、TaskType/StreamType、AwaitExpr/YieldStmt、任务所属 Block scope 以及已经检查合法的引用来源。中端确定暂停点、帧字段、恢复函数、调度器调用与 GC 根。

### 15.2 task_owner 与流

Async 调用创建任务，task_owner 指最近源码词法 Block。Generator 创建惰性流，不使用任务登记的 task_owner；流归属仍由变量/表达式 scope 和流放弃规则决定。FullExpression scope 不能成为结构化任务所有者。

### 15.3 AwaitExpr

task 是 TaskType Value；结果类型为 TaskType.result。结果 void 则 Category.Void，不能 let 绑定；其余为 Value。同一句柄多次 await 合法，中端不能把第二次 await 当成第二次执行任务。

异步返回显式引用或借用结果如何存入任务帧并对调用者保持有效尚需单独约定。本稿仅接受 Async/Generator 的 result.mode=Value，遇到借用结果标记 PendingDecision，而不是偷偷按指针传输。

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

前端不展开溢出检查、不算字节地址、不生成虚表、不将 async 变状态机、不生成 LLVM phi。

### 16.2 中端入口校验顺序

1. 版本、基线、资源限制和支持特性。
2. FileId/ModuleId/ScopeId/TypeId/DeclId/ExprId/StmtId/BorrowId 范围。
3. NodeId 唯一、源位置有效，scope 父链无环。
4. 声明类型、所有者、参数、成员、函数体和模块归属一致。
5. 求值子树无环，函数体/分支体/循环体实际为 BlockExpr；If.else_branch 额外允许嵌套 IfExpr。
6. ExprInfo 与节点 payload 的类型、类别、权限一致。
7. Read/Convert/Bind/Assign 的输入输出满足对应规则。
8. 实参、receiver、调用类别、结果模式、builtin 和参数效果合法。
9. 分支结果、循环变量、return/break/continue/yield 目标正确。
10. 借用事实完整、owner 可用、动态验证能力匹配。
11. SemanticChecks 全真且 pending_decisions 为空，才进入正式 lowering。

入口校验不是重新实现整个前端：不重做名字查找、重载选择或完整数据流生存期证明。SemanticChecks 是生产方声明，不是密码学证明，中端仍拒绝结构明显自相矛盾的输入。

### 16.3 诊断区分

| 类别 | 示例 | 处理 |
|---|---|---|
| 前端源码诊断 | 未声明名字、非法重载、返回局部引用 | 前端拒绝，不交成功包 |
| AST 契约错误 | ExprId 越界、Call 指向变量、缺 Read | 中端报告接口错误与节点/源位置 |
| 功能尚未支持 | 当前中端未实现生成器 lowering | 报告支持范围，不归咎合法源码 |
| 未决语义 | 裸 &array、UTF-8 字节值域 | 保留 PendingDecision，停止正式 lowering |
| 运行时失败 | 非常量除零、数组越界 | lowering 为检查及 trap |

建议接口错误使用独立 `NVC-AST-*` 编号，避免与 Nova 用户源码诊断混淆。正式编号待错误协议冻结；目前不得当成规范已有编号。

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

示例显式写数组类型以避开裸 &array 的未决语义。每个 Index 是独立源码求值；同一索引写在两处不能只求一次。目标边界检查必须在 RHS/写回之前按规定顺序发生。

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
| 构造和共享字段初值 | constructor、super、initializer_self | 字段初值只执行一次 |
| override 与 super | 静态方法身份和 dispatch | 虚/直接调用区分 |
| UTF-8/切片 | 未决语义显式标记 | 不默默按 ASCII 或裸槽位处理 |
| await/yield/离开块 | 任务、流类型与归属 | 暂停、恢复和退出等待正确 |

### 18.2 必须拒绝的非法交接包

ID 越界；重复 NodeId；scope 父链成环；表达式求值环；Call 指向变量；函数体非 Block；Read 输入为 Value；mutable Bind 输入只读；非 bool 条件；分支类型不匹配；实参缺转换；Break 指向 match；引用返回缺来源；异步任务缺 task_owner；源位置超文件范围；原生 async；未认可普通函数被标为 Initialize 输出原语。

这些属于契约测试，不用合法源码绕一圈才能构造。前中端各自可以手工构建小 AST，独立开发。

### 18.3 已发现且仍需共同裁决的问题

| 编号 | 问题 | 本稿处理 |
|---|---|---|
| O01 | 裸 &array 的元素/维度与专门化策略 | 不制造假类型；相关包不能正式 lowering |
| O02 | UTF-8 按字节索引与 char 0..127 | 标记受影响 Index/迭代，不改变值域 |
| O03 | string 切片返回 &string 的描述符与逃逸规则 | 保留 Slice/Borrow/owner，等待语义与 ABI 裁决 |
| O04 | range 内部推进溢出 | 结构固定，执行策略未冻结 |
| O05 | 数组表达式字面量与静态存储规定 | 不擅定共享/逐次分配或动态初值支持 |
| O06 | 异步持有调用期临时借用 | 不假定同步调用结束后裸借用仍有效 |
| O07 | async/生成器的显式引用结果 | 当前不接受，等生存期/任务 ABI 约定 |

合并版 int→binary64 失精阈值的笔误不需要改变 AST：i32→binary64 可精确表示，Convert.IntToFloat 正常保留。对象句柄物理布局、GC 算法、vptr 构造切换和运行时符号等另由中端设计确定，不写成前端必须提供的字段。

PendingDecision 非空表示可以评审结构，不能宣称完整语义合法。基础结构可以先按本稿实现；上表未决项不因我们写完头文件而自动消失。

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
struct TaskType { DeclId function; TypeId result; };
struct StreamType { DeclId function; TypeId element; };
using Type = std::variant<BuiltinType, ClassType, FixedArrayType, TaskType, StreamType>;

enum class BindingMode { Value, MutableAlias, ReadOnlyAlias, CallReadOnlyAlias };
enum class ResultMode { Value, MutableBorrow, ReadOnlyBorrow };
struct ResultSpec { TypeId type; ResultMode mode; };
enum class Visibility { Public, Protected, Private };
enum class Storage { Parameter, Local, InstanceField, StaticField, GlobalConstant };
enum class ParameterRole { User, Self };
enum class ExecutionKind { Sync, Async, Generator };
enum class Linkage { Internal, Exported, ImportedNova, ImportedNative };
enum class BuiltinOperation {
  None, Input, Print, Println, Format, ArrayLength, StringLength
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
enum class ParameterEffectKind { None, Read, Write, ReadWrite, InitializeOnNormalReturn };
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
  UntypedArrayParameter, Utf8ByteAsChar, StringSliceBorrow, RangeAdvanceOverflow,
  ArrayLiteralStorage, AsyncTemporaryBorrow, AsyncBorrowResult
};
struct PendingDecision { OpenIssue issue; NodeId node; std::string detail; };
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

失败返回诊断列表，不输出半合法模块冒充成功；成功返回中端独立拥有的 IR 模块。此处暂不冻结具体 Expected/Result 模板，避免为了 AST 交接绑死整个编译器的错误处理实现。

### 19.2 本稿的验证范围

数据结构可以单独提取为头文件并进行 C++17 语法检查；这只能验证 C++ 定义自洽，不能替代 AST 合法性检查、语言实现或前中端联合验收。后续实施时必须补充第 18 节的正反样例。
