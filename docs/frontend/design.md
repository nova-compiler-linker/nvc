# NVC 前端设计与实现说明

## 1. 文档目的

本文说明 NVC 前端的实现架构、处理阶段、语义分析结果、公共调用接口、Typed AST 数据结构、交付约束和验证范围。

前端接受一个或多个 Nova 源文件，完成词法分析、语法分析和语义分析，成功后返回 `nova::ast::v1::TranslationUnit`，供中端 lowering 消费。前端的输出层级是语义分析完成的 Typed AST。

## 2. 前端接口

一次编译接收输入文件列表、逻辑 package 名和语义基线标识。每个输入文件构成一个模块，模块名由文件 basename 去掉末尾 `.nova` 得到。导入解析支持本次 `packageName`、预导入的 `uni` 和内建 `math`；其它 package 导入会产生导入解析诊断。

成功结果包含完成名称解析、类型检查和流检查的 `nova::ast::v1::TranslationUnit`。词法、语法、文件读取或语义错误通过 `FrontendResult::diagnostics` 返回，失败结果的 `translationUnit` 为空。前端输出层级为 Typed AST；中端以该对象作为 lowering 输入。

## 3. 模块结构与编译期数据生命周期

### 3.1 代码组织

| 路径 | 组件 | 主要责任 |
| --- | --- | --- |
| `include/nova/Frontend.h`、`src/Frontend.cpp` | 前端外观 API 与编译驱动 | 创建编译上下文，按阶段调用 Lexer、Parser、Sema 和 ContractEmitter |
| `include/nova/Support/`、`src/Support/` | `SourceManager`、`DiagnosticEngine` | 持有源码快照、转换源位置、累积及渲染诊断 |
| `include/nova/Lex/`、`src/Lex/` | Token、Lexer | 词法分类、字面量解析和词法诊断 |
| `include/nova/Parse/`、`src/Parse/` | Parser | 递归下降解析、内部 AST 构造和 panic-mode 恢复 |
| `include/nova/Ast/`、`src/Ast/` | 内部 AST、类型池和 AST arena | 保存语法节点、声明、作用域及语义注释 |
| `include/nova/Sema/`、`src/Sema/` | Sema | 多阶段名称、类型、类、表达式和流检查 |
| `include/nova/Lower/`、`src/Lower/` | ContractEmitter | 发射共享 Typed AST，提供面向调试的文本转储 |
| `include/nova/Contract/NovaAST.h` | 前端兼容入口 | 包含中端维护的 Typed AST 可编译 schema |

前端库由 `cmake/frontend.cmake` 中的 `nova_frontend` 静态库构建，公开 include 根目录为 `include/`，语言标准为 C++17；其依赖为 C++17 标准库。

### 3.2 一次编译的所有权

`compileFrontend` 和 `compileFrontendFromMemory` 各自创建 `SourceManager`、`DiagnosticEngine` 和 `AstContext`。Parser 与 Sema 产生的内部 AST 节点由 `AstContext` arena 持有，在该次调用中统一存活。ContractEmitter 将数据复制/映射到值语义的 `TranslationUnit`，由 `FrontendResult` 持有；内部 AST 和源码管理器随后随调用退出而释放。

内部 AST、Sema 和 `SourceManager` 的生命周期止于前端调用返回。调用方通过 `FrontendResult` 持有 Typed AST；Contract 的 `FileId` 指向 `TranslationUnit.files` 中保留的源码快照，节点的源码 span 使用这些快照中的 UTF-8 字节偏移。

### 3.3 编译上下文与模块

输入文件顺序会影响主模块及表项的确定性顺序。每个输入文件产生一个主模块；Sema 还会追加合成的 `uni` 和 `math` 接口模块。前端先注册这两个内建接口的伪源文件，以便合成声明也有有效的文件来源。`primary_modules` 标记调用方输入模块，`modules` 则包含主模块及合成接口模块。

文件显示路径用于诊断和交接；模块名是逻辑名。顶层声明按模块作用域执行名称冲突检查。

## 4. 前端流水线

```text
输入文件或内存源码
        │
        ├── 注册源码快照与内建伪文件
        ▼
  Lexer → Parser（每个输入文件）
        ▼
  Sema：模块/导入 → 声明和类型 → 类 → 常量 → 函数体 → 流检查
        ▼
  错误检查 ──有错误──→ 返回诊断，TranslationUnit 为空
        │ 无错误
        ▼
  ContractEmitter → TranslationUnit v1.0
```

| 顺序 | 实现阶段 | 输入与关键操作 | 成功后的不变量 |
| --- | --- | --- | --- |
| 1 | 输入登记 | 文件 API 以二进制方式读取源码；内存 API 接收 `(displayPath, content)`。登记 `uni`、`math` 伪文件和用户文件。 | 每个源范围均可关联到一个本次调用的源码快照。 |
| 2 | 词法分析 | `Lexer::tokenize` 扫描完整缓冲区，输出一个 EOF token；按最长匹配识别双字符运算符。 | token 的 begin/end 是源码字节偏移；已解码字符串和字符值保存在 token 中。 |
| 3 | 语法分析 | Parser 为每个源文件建立一个 `ModuleInfo`；使用递归下降解析声明、类型、语句和表达式。 | 语法树保留源码顺序，尚未解析的名字和类型放在 ParseOutput 的待解析记录中。 |
| 4 | 模块与导入 | 建立包/模块作用域，建立内建接口模块，解析 `uni`、`math` 和同包模块导入。 | 支持的导入目标具有明确模块归属；其它 package 导入产生解析诊断。 |
| 5 | 声明与类型 | 注册顶层声明，解析类型别名、字段、参数、返回类型；合并类外成员定义。 | 函数签名和声明类型已决议；前向声明可参与同一模块的名字解析。 |
| 6 | 类语义 | 解析基类，检查继承环、成员冲突、override、构造规则及特殊 hook 签名；按规则合成默认构造器和 `self`。 | 类声明的继承、成员和构造语义已显式记录。 |
| 7 | 常量 | 对包级常量和静态字段进行目标类型检查与编译期求值验证。 | 静态初始化满足当前实现的常量表达式约束。 |
| 8 | 函数体 | 检查表达式、语句、调用、引用/视图、数组和 async/generator 用法；必要时插入转换及合成节点。 | 表达式具有类型、类别、可访问性、完成状态及适用的借用事实。 |
| 9 | 流检查 | 执行确定性初始化、借用生命周期和返回路径检查，并形成函数语义摘要。 | 进入交接的语义事实可直接由中端消费。 |
| 10 | Contract 发射 | 只有诊断引擎没有 Error/Fatal 时执行；按确定遍历顺序分配 ID、发射节点、修补跨表引用并按输入用法生成 lowering 标记。 | `TranslationUnit` 的版本、语义基线、表项和 ID 引用自洽。 |

Parser 对结构错误采用局部同步恢复，在声明、语句或分隔符边界继续解析，以便收集更多错误。Contract 发射以诊断中不存在 Error/Fatal 为前置条件。

## 5. 词法与语法实现

### 5.1 词法行为

Lexer 实现 `include/nova/Lex/Keywords.def` 与 `Punct.def` 中列出的关键字及标点。源码换行支持 LF、CRLF 和单独 CR；`#` 开始到行末的注释作为空白处理；首行符合脚本行形式 `#!/` 时跳过该行。标识符扫描采用 ASCII 字母、数字、下划线和 `$` 字符集合，关键字在扫描后分类。

数值 token 支持十进制、十六进制和二进制整数字面量，以及含小数点或指数的浮点字面量。整数原始幅值保留在 token 中，范围判断由 Sema 完成；词法阶段对过大的幅值饱和标记，避免整数解析累积溢出。字符串字面量解码规定的转义并保留 UTF-8 内容；源码字符字面量限制为单个 ASCII 字符。非法字符、格式不完整的数值和字符串/字符字面量产生带源范围的词法诊断。

### 5.2 语法结构

Parser 对一个源文件解析出以下顶层结构：导入、函数、类、类型别名和常量。函数及类成员记录参数、显式返回类型、执行类别和函数体；类可含访问分组、静态成员、override 成员和单一显式访问级别的基类。成员函数定义可以在类外出现，随后由 Sema 与类内声明按签名匹配并合并。

函数体语法包括局部 `let`、`const` 与类型别名，表达式语句、`return`、`break`、`continue`、`yield`、`while`、`for-in`，以及块尾表达式。表达式解析按优先级分层实现逻辑、比较、算术、一元和后缀运算，并支持调用、成员访问、索引、字符串切片、数组字面量、赋值、多目标赋值、`if`、`match`、块表达式和 `await`。`elseif` 被规范化为右嵌套的 If 节点；逗号在调用参数和索引中由各自语法层消费，避免与多目标赋值混淆。

具体语法接受范围由 Lexer/Parser 实现以及 `tests/test_lexer.cpp`、`tests/test_parser.cpp` 的回归共同刻画。

## 6. 语义分析

### 6.1 名称、模块与声明

Sema 先登记模块声明，再解析使用关系。函数名可形成重载组；其他声明按其命名类别执行冲突检查。前端检查本包模块间引用、导入模块名与本地名称冲突、限定名称、类型名称和成员可见性。`uni` 为预导入接口，显式 `import uni;` 是无操作；`math` 通过内建模块提供；同包模块由本次输入列表提供。外部 package 的解析结果由包管理层交给编译流程。

`uni` 提供 `print`、`println`、`input`、`input_int`、`input_float` 和 `exit` 等内建声明。`math` 模块提供整数 `abs(int)`、浮点 `abs(float)`、`fabs`、`sin`、`cos`、`sqrt`、`floor`、`ceil`、双参数 `pow`，以及浮点常量 `PI` 和 `E`；同名 `abs` 通过重载解析区分参数类型。

函数参数和返回类型支持类型池中的内建类型、类、固定数组、数组参数及引用绑定形式。局部变量可由初始化表达式推导类型；声明类型别名在内部解析为规范类型。包级常量和静态字段需要类型标注及初始化器。顶层声明先注册再解析相关签名，使同一模块内的前向引用可被解析。

### 6.2 类型、表达式和转换

每个已检查表达式都附带 `ExprInfo`：语义类型、`Value`/`Place`/`Borrow`/`Void` 类别、读写和对象可变性、是否可能正常完成，以及适用的借用事实。读取 place 会显式形成 Read 节点；赋值目标与值保持各自节点；合法的隐式和显式转换被改写为 Convert 节点并标出转换种类及来源。

调用检查负责参数个数和类型、重载候选排序、接收者匹配、绑定方式及参数效果。解析成功后，Call 节点携带精确的函数声明、Direct/Virtual/Super/Builtin dispatch、receiver、参数顺序和调用作用域；这些字段表达已完成的调用解析结果。构造表达式记录目标类、构造函数和参数绑定。`length` 属性/方法在语义树中归一化为内建长度调用。

语义检查还包括数值范围、数值提升、类型一致性、布尔操作数、分支结果类型、数组形状和元素类型、索引表达式类型、字符串切片及 `none` 的允许位置。固定数组字面量的维度形状由 Sema 验证，并在 Contract 中按行优先序展平。中端 lowering 负责整数运行时溢出、除零和动态索引检查。

### 6.3 类、继承与构造

类处理包括基类名称解析、继承环拒绝、继承链字段名冲突、同类字段/方法名冲突、访问检查、override 校验、类外方法定义匹配、构造器规则和 `__to_string__` hook 签名检查。缺省构造器及实例字段初始化所需的 `self` 由 Sema 合成并标为合成节点。派生类构造器必须在首条语句显式调用基类构造器；`super` 与虚调用在交接中使用不同 dispatch 类别。

前端交付类声明、基类、字段与方法关系；对象字节布局、虚表槽位和运行时分配策略由后续阶段处理。

### 6.4 常量和控制流

常量求值器处理当前实现允许的字面量、常量引用、算术/逻辑操作和显式数值转换。包级常量及静态字段的初始化需满足常量约束；数组和字符串字面量有静态初始化的单独接纳路径。调用、构造、await 和 yield 不作为普通编译期常量表达式。

块节点记录语句列表和可选尾表达式。Sema 计算表达式完成状态，用于判断分支/块是否可正常结束；它检查非 void 函数的返回路径，拒绝无效的 break/continue 目标，并将跳转解析为具体循环节点。逻辑短路和赋值求值次序的具体 lowering 由中端按语言规范实现。

### 6.5 初始化、引用与借用

流检查区分绑定是否可重新赋值、引用对象是否可变、调用期只读引用及值参数。Sema 要求可写别名绑定到满足规则的稳定可写左值，检查引用和字符串视图的生命周期，并追踪根声明、owner、使用区域、借用依赖和静态验证结论。借用返回摘要记录返回来源是否来自参数、self、静态存储或堆对象。

调用摘要携带参数/receiver 的读写效果以及正常返回或条件返回时的初始化效果。确定性初始化检查使用这些效果传播状态，例如只有条件调用返回 true 时才确认对应输出参数已初始化。这些效果作为中端初始化状态分析的输入。

### 6.6 Async 与 Generator

async 函数调用具有 Task 类型；生成器调用具有 Stream 类型。两类调用都记录词法块任务 owner。async 函数体含有 yield 时，Sema 将执行类别归为 Generator。`await` 只接受 Task 语义，可出现在 Async 或 Generator 执行类别中；`yield` 是语句并检查生成器上下文及元素类型。生成器要求显式、非 void 的元素类型。Stream 遍历也要求当前函数处于 Async 或 Generator 执行类别。

这些节点在前端保持高层语义。任务帧、暂停/恢复、调度、Stream 迭代协议和离开异步词法块时的等待由中端及运行时接口承接。

## 7. 诊断与失败语义

前端诊断类型定义在 `nova::Diagnostic`，由本模块的 `DiagnosticEngine` 收集。诊断携带严重级别、稳定代码、消息、SourceRange 和可选关联 note；当前格式化文本为 `path:line:column: severity[code]: message`，在短范围内附带源码片段。常见代码域包括词法/语法、名称/导入、类型/转换、初始化、控制流、重载/调用、类/继承、数组/借用和 async/generator。

源码 offset 为从 0 开始的 UTF-8 字节偏移，范围为半开区间 `[begin, end)`。前端诊断展示的列号按 Unicode 码点计数；这与 Typed AST 中保持字节偏移的 `SourceSpan` 是不同单位。LF、CRLF 和 CR 均作为换行处理。

`FrontendResult` 提供 `success`、可选 `translationUnit`、结构化 `diagnostics` 和对应的 `renderedDiagnostics`。文件不可读取时产生 Fatal 诊断；词法、语法或语义错误使 `success == false`，此时 `translationUnit` 为空。错误并存时按报告顺序保留；调用方可使用结构化代码分类，并用渲染文本呈现给用户。

前端使用 `nova::Support::DiagnosticEngine` 收集诊断，并通过 `DiagnosticEngine::render` 生成文本诊断。

## 8. Typed AST 交接

### 8.1 交接版本和语义标识

前端通过 `nova::ContractEmitter` 生成共享类型 `nova::ast::v1::TranslationUnit`。当前 contract version 为 `1.0`。`semantic_baseline` 保存调用方提供的语义版本标识；默认值由 `FrontendOptions` 设定，调用方可覆盖。共享 schema 定义在 `include/nvc/lowering/TypedAST.h`；`include/nova/Contract/NovaAST.h` 提供前端兼容包含入口。

共享类型是同进程 C++ 数据结构。`dumpTranslationUnit` 提供供调试和检查使用的可读转储；前端 API 返回内存中的 Typed AST 对象。

### 8.2 节点、ID 和引用

Contract 中 File、Module、Scope、Type、Decl、Expr、Stmt 和 Borrow 表使用从 1 开始的 ID；0 表示 absent/invalid，optional 引用通过 optional 状态表示。`NodeId` 在声明、表达式和语句三张节点表间全局唯一；表 ID 的作用域为所属 `TranslationUnit`。

Emitter 先收集并分配声明身份，再发射作用域、类型、表达式、语句和借用记录，最后填充声明及模块表并修补跨表引用。固定遍历顺序使表项和 ID 分配具有确定性。

### 8.3 TranslationUnit 数据模型

`TranslationUnit` 由版本头、语义检查标记和按类型分开的表组成：

| 字段 | 内容 |
| --- | --- |
| `contract_version` | 当前为 `{1, 0}`。 |
| `semantic_baseline` | 从 `FrontendOptions::semanticBaseline` 复制的语义版本标识。 |
| `checks` | 前端已完成的名称/类型、重载/访问、确定性初始化、静态借用生命周期、控制流/返回、async 使用检查标记。 |
| `files` | 显示路径与 UTF-8 源码快照。 |
| `scopes` | Package、Module、Function、Block、Iteration、FullExpression 作用域及父级、所属模块。 |
| `types` | Builtin、Class、FixedArray、ArrayParameter、Task、Stream 类型。 |
| `declarations` | Variable、Function、Class、TypeAlias 声明及其模块、作用域、可见性和类归属。 |
| `expressions` | 表达式 payload 及 `ExprInfo`。 |
| `statements` | 表达式、声明、循环、return、break、continue、yield 等语句节点。 |
| `borrows` | 借用来源、根声明、owner、使用区域、依赖项和生命周期检查结果。 |
| `function_summaries` | 参数/receiver 效果以及借用返回来源摘要。 |
| `modules` | 模块名、package 名、作用域、导入边和声明列表。 |
| `primary_modules` | 本次输入的源模块 ID。 |
| `pending_decisions` | Contract 对本次输入中特定 lowering 协议用法的记录。 |

`FileId` 与 `SourceManager` 注册顺序相同并偏移 1。前端在用户文件前登记 `<builtin:uni>` 与 `<builtin:math>`，因此首个用户源文件通常不是 `FileId{1}`。`SourceSpan.begin/end` 是 UTF-8 字节偏移，`end` 为开区间边界。合成声明和节点使用有效源范围，并以 `NodeHeader.origin = Synthesized` 标识。

`Scope.parent` 表示词法父级，`Scope.module` 指向所属模块。Package、Module、Function、Block、Iteration 和 FullExpression 保持为独立作用域类型。模块记录包含 imports 和声明 ID；`primary_modules` 单独标记用户输入模块。

声明公共头部包含 `NodeHeader`、名称、模块 ID、scope ID、可选类 owner 和可见性。函数 payload 包含用户参数（源顺序）、可选 `self`、结果类型与结果模式、同步/异步/生成器类别、链接类型、内建操作、构造器/静态标记、override 目标、函数 scope 和可选 body。类 payload 保存可选基类及继承可见性、成员顺序和实例字段初始化所需的 `initializer_self`。变量 payload 保存类型、存储种类、绑定/只读属性和可选 initializer。

表达式记录通过 `ExprInfo` 关联语义类型、类别、访问属性、完成状态和可选 BorrowId。payload 覆盖布尔/字符/整数/浮点/字符串/none/数组字面量、声明引用、Read、Unary、Binary、Convert、临时值、引用绑定、赋值、多目标赋值、Call、Construct、Field、Index、StringSlice、Block、If、Match 和 Await。Statement payload 覆盖 ExprStmt、DeclStmt、While、ForRange、ForEach、Return、Break、Continue 和 Yield。所有子节点均通过 ID 引用相应节点表。

`FixedArrayType` 使用叶子元素类型和完整维度列表表达多维数组；`ArrayParameterType` 的可选元素类型用于区分 `array[T]` 与擦除元素类型的裸 `array` 参数。`TaskType` 和 `StreamType` 分别引用生产函数及结果/元素类型。`TypeAliasDecl` 保存展开后的规范类型。

### 8.4 主要语义字段

| 字段 | 定义与消费含义 |
| --- | --- |
| `ExprInfo.category` | `Value` 为普通值，`Place` 为可寻址对象，`Borrow` 为借用值，`Void` 为无值结果。 |
| `ExprInfo.access` | 分别表示是否可读、是否可写 place、是否可修改对象。 |
| `ExprInfo.completion` | `MayComplete` 或 `NoNormalCompletion`，描述表达式是否可能正常完成。 |
| `ReadExpr` | 已检查的 place-to-value 读取；place 本身仍由其子表达式表示。 |
| `ConvertExpr` | `CharToInt`、`IntToFloat`、`FloatToInt`、`IntToChar`、`DerivedToBase` 之一，并标记 Explicit/Implicit。 |
| `CallExpr` | 精确 callee ID、Direct/Virtual/Super/Builtin、call scope、可选 receiver、receiver effect、按源顺序的参数和可选 task owner。 |
| `CallArgument` | 表达式 ID、Value/MutableAlias/ReadOnlyAlias/CallReadOnlyAlias 绑定方式和参数效果。 |
| `ParameterEffectKind` | None、Read、Write、ReadWrite、InitializeOnNormalReturn、InitializeOnTrueReturn。 |
| `BorrowFact` | LocalSlot、ParameterSlot、ParameterBorrow、StaticStorage、HeapInterior、View 来源；可带 root declaration、已求值 owner、依赖和 use region。 |
| `FunctionSemanticSummary` | 参数效果、receiver 效果、借用返回参数索引，以及 self/static/heap 借用返回可能性。 |
| `BreakStmt` / `ContinueStmt` | 直接引用目标循环 StmtId。 |
| `ForRangeStmt` | 保存 start/stop/step；缺省值由合成 literal 表示。 |
| `ArrayLiteral` | 固定数组元素按行优先序展平，形状保存在 FixedArrayType.dimensions。 |

Place/Borrow 的 `ExprInfo.type` 表示对象语义类型；Task 和 Stream 分别通过 TaskType/StreamType 表达。async 和 generator 调用的 `task_owner` 指向最近词法 Block scope。StringSlice 节点保存 source string、begin 和 end 表达式，BorrowFact 保存对应 owner。

BlockExpr 保存语句列表及 optional tail；tail 表达式决定该 block 的结果类型与完成状态。IfExpr 的 then 分支是 BlockExpr，else 分支为空、BlockExpr 或右嵌套 IfExpr。MatchExpr 保存 subject、按源码顺序排列的 arms 和可选 else block；每个 arm 保存 value 或 predicate pattern 及 BlockExpr body。多目标赋值分别保存 targets 与 values 中的节点引用，每个位置代表一次独立求值。ForEach 的 iterable kind 区分 array、string、string slice 和 stream。

### 8.5 必须保留的语义

| Contract 内容 | 下游含义 |
| --- | --- |
| `ExprInfo.type/category/access/completion/borrow` | 类型、值类别、访问能力、正常完成状态和借用事实；Place/Borrow 的 type 表示被引用对象类型。 |
| `ReadExpr`、`ConvertExpr` | 前端确定的读取位置及转换类型；中端按节点信息实现相应操作。 |
| `CallExpr.callee/dispatch/arguments` | 已确定的被调函数、调用类别和按源顺序绑定的参数；各 dispatch 值对应不同的调用 lowering。Super 表示固定基类调用，Virtual 表示按动态类型派发。 |
| `CallArgument.effect`、`receiver_effect` | 参数或接收者的读取、写入和初始化条件摘要。 |
| `BreakStmt.loop`、`ContinueStmt.loop` | 已解析的目标循环 ID；下游按该引用生成控制流。 |
| `BorrowFact.owner_value/dependencies/use_region` | 借用的 owner、依赖关系和有效区域；字符串切片保留 owner 与范围表达式。 |
| `FunctionDecl.execution`、TaskType/StreamType、`task_owner` | 区分普通 async 与生成器，并记录异步调用的作用域归属。 |
| `NodeHeader.origin` 与 `SourceSpan` | 区分源码节点和合成节点，并映射到 UTF-8 字节范围。 |

### 8.6 lowering 协议信息

`pending_decisions` 是 TranslationUnit 级的条件性记录。每条包含 issue、kind、关联 NodeId、条款标识和 detail。前端当前会按以下输入形态生成 `InterfaceDesign` 记录：

| Issue | 触发条件 | Contract 中记录的协议主题 |
| --- | --- | --- |
| `ArrayShapeProtocol` | TranslationUnit 使用擦除形状的数组参数（`array[T]` 或裸 `array`）。 | 中端与运行时之间的数组 shape 传递。 |
| `StringViewABI` | 函数返回视图借用、表达式绑定视图借用，或调用参数携带视图借用。 | 视图描述符及跨调用 owner 保持。 |
| `AsyncBorrowLifetime` | async 函数调用使用 `CallReadOnlyAlias` 参数绑定。 | 暂停期间任务帧对临时只读借用来源的保持。 |

每种 issue 在一个 TranslationUnit 中至多生成一条记录。数组 shape 记录关联首个数组参数声明的 NodeId；字符串视图和 async 临时借用记录使用专用 NodeId。`spec_reference` 与 `detail` 保留在 Contract 中供下游读取。当前源码写入的 detail 文本分别描述数组 shape 传递、字符串视图 owner 保持和 async task-frame 生命周期协议。

Lowering 校验器将 InterfaceDesign 类别中的 ArrayShapeProtocol、StringViewABI 和 AsyncBorrowLifetime 识别为可继续处理的协议记录；这些记录不会单独导致 lowering 失败。没有触发上述输入形态时，`pending_decisions` 为空。其它 OpenIssue 枚举值当前未由前端 Emitter 生成。

`SemanticChecks` 的字段为 `names_and_types`、`overloads_and_access`、`definite_initialization`、`static_borrow_lifetimes`、`control_flow_and_returns` 和 `async_usage`。当前 Emitter 将这些字段写为 true，表示相应前端检查已执行。运行时安全检查与 IR lowering 在中端完成。

### 8.7 交接对象的消费条件

正式 lowering 要求 contract 版本、语义基线和前端检查标记受支持，并要求调用方选择已支持的目标与 Runtime ABI。消费端还会验证 ID 与表引用、源范围、模块/作用域/声明归属、类型和节点 payload、表达式语义事实、调用效果及借用关系。

前端可能发出的 `ArrayShapeProtocol`、`StringViewABI` 和 `AsyncBorrowLifetime` 均为带 `InterfaceDesign` 类别的条件性记录；当前 lowering 接受这些协议记录并继续校验 AST。其它不受支持的决策记录会导致 lowering 失败。

## 9. 公共 API 与调用约定

公开入口在 `include/nova/Frontend.h`：

```cpp
#include "nova/Frontend.h"
#include <iostream>

int main() {
  nova::FrontendOptions options;
  options.inputFiles = {"main.nova", "helper.nova"};
  options.packageName = "app";
  nova::FrontendResult result = nova::compileFrontend(options);
  if (!result.success) {
    for (const std::string& d : result.renderedDiagnostics)
      std::cerr << d << '\n';
    return 1;
  }
  const auto& typedAst = *result.translationUnit;
  // 将 typedAst 交给中端。
  return 0;
}
```

| API/字段 | 含义 |
| --- | --- |
| `FrontendOptions::inputFiles` | 本次编译的源码路径列表；每个文件是一个模块。 |
| `FrontendOptions::packageName` | 逻辑包名，默认 `main`。 |
| `FrontendOptions::semanticBaseline` | 写入 TranslationUnit 的语义基线标识。 |
| `compileFrontend` | 从路径读取源码并执行完整前端流程。 |
| `compileFrontendFromMemory` | 测试和工具接口，参数为 `(displayPath, content)` 列表与包名。 |
| `FrontendResult::diagnostics` | 结构化诊断及原始消息。 |
| `FrontendResult::renderedDiagnostics` | 与结构化诊断同序的预渲染文本。 |
| `FrontendResult::translationUnit` | `success == true` 时包含完整交接对象；失败时为空。 |

调用方将待编译 package 的 Nova 模块一次性提供给前端。编译器主驱动可使用 `nvc::driver` 将该 API 与中端串接；前端 API 也可由独立工具直接调用。

## 10. 构建、测试与需求追溯

### 10.1 构建

仓库要求 CMake 3.21+ 和支持 C++17 的编译器。完整开发构建使用仓库的 `clang-debug` / `clang-release` 预设。单独构建前端及其测试：

```sh
cmake -S . -B build/frontend \
  -DNVC_BUILD_MIDDLE=OFF -DNVC_BUILD_RUNTIME=OFF \
  -DNVC_BUILD_TESTS=ON -DBUILD_TESTING=ON
cmake --build build/frontend --parallel
ctest --test-dir build/frontend --output-on-failure
```

`NVC_ENABLE_SANITIZERS=ON` 为前端库及其消费者启用 AddressSanitizer 和 UndefinedBehaviorSanitizer。

### 10.2 自动化测试与实现追溯

| 验收主题 | 主要测试 | 当前测试关注点 |
| --- | --- | --- |
| 词法分类与边界 | `tests/test_lexer.cpp` | 运算符最长匹配、换行/注释、数值和字符串转义、字符 ASCII 限制、非法字符及损坏字面量。 |
| 语法树与恢复 | `tests/test_parser.cpp` | 优先级、多目标赋值、索引逗号、if/match/class/block/for 形状、导入位置、嵌套声明拒绝和多处语法错误恢复。 |
| 类型与表达式语义 | `tests/test_sema.cpp` | 数值提升、字面量范围、void/none 上下文、分支类型、重载、显式转换、数组索引和数组形状。 |
| 流与借用语义 | `tests/test_sema.cpp` | 确定性初始化、条件输出参数、引用绑定/生命周期、借用返回、字符串视图 owner。 |
| 类与执行类别 | `tests/test_sema.cpp` | 构造、字段初始化、继承与 super、override、静态成员、async/await/generator 规则。 |
| Contract schema 输出 | `tests/test_contract.cpp` | Contract 头、ID 唯一性、内建声明、转换、调用效果、多目标赋值、数组展平、task owner、dispatch 和借用引用。 |
| 失败和结构稳定性 | `tests/test_frontend_robustness.cpp` | 缺失输入文件诊断、错误结果的 TranslationUnit 为空、多模块引用及源 span/ID 范围。 |
| 变异输入鲁棒性 | `tests/test_frontend_fuzz.cpp` | 固定种子生成 500 个受界限程序及种子变异；检查前端稳定性及错误结果状态。 |
| 源码样例与多模块集成 | `tests/test_integration.cpp` | 规范样例、类/继承、引用、async 和多模块源码编译；检查多模块声明的实际归属及内建 `math` 声明归属，并验证 Contract 类型引用基本一致性。 |

CTest 测试名分别为 `lexer`、`parser`、`sema`、`contract`、`frontend_robustness`、`frontend_fuzz` 和 `integration`。
