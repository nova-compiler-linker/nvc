# 前端 → 中端 Typed AST 契约 v1

> 历史初稿：已由 `Nova-AST交接契约-单文件版.md` 替代。后续共同评审以单文件版正文及其内嵌 C++ 定义为准；本文件仅供追溯。

状态：第一版接口设计，供前中端共同评审；基础结构可按本文实现。语言争议项不因接口字段存在而自动定稿。中端明确负责 lowering。

配套 C++ 数据结构见 `typed-ast-v1.hpp`。它是可检查语法的设计样稿，放在文档目录；不是编译器实现，也没有要求前端重写已有 AST。

## 1. 交付边界

前端交付已完成语义分析的 Typed AST。中端接收只读 TranslationUnit，验证契约后完成全部 Nova 语义降级、IR 构造、优化和校验。

前端负责名字解析、类型推导与检查、重载选择、访问权限、继承/override/构造合法性、确定性初始化、静态引用生命周期、控制流合法性及 async 使用规则。中端负责字段偏移、虚表槽位、函数 ABI、内存表示、溢出/边界等动态检查、CFG/SSA、暂停状态和运行时调用。

前端不交 LLVM IR、字节偏移、虚表槽位、寄存器或状态机。类成员调用只指定已解析方法身份与分派种类。

语义基线是《Nova语言规范-合并版.md》。用独立 semantic_baseline 标识团队裁决版本；不能因文件名相同就认为语义版本一致。

## 2. 物理结构与所有权

采用独立的声明表、表达式表、语句表、类型表、作用域表和借用事实表。树的子节点通过强类型 ID 引用，声明关系构成语义图。这是交接格式，不限制前端内部使用继承类、访问者或 arena。

- 每类表的 ID 值为从 1 开始的索引，访问下标为 value - 1。0 非法；缺省使用 optional，不混用 0。
- NodeId 在整个交接单元内唯一，用于诊断；不能拿它索引某一类节点表。
- DeclId、ExprId、TypeId 等不能互换；ID 在 TranslationUnit 存活期间保持稳定，不是跨构建永久身份。
- 前端或适配器拥有 TranslationUnit；整个中端处理期间不得修改或释放它。中端 IR 自行拥有存储，返回时不得依赖 AST 对象地址。
- SourceSpan 是 UTF-8 源文件中的半开字节区间 [begin,end)。合成节点也关联来源位置，并标记 Synthesized。
- 基础表达式子树不共享有求值行为的节点。DeclRef/TypeId 可以反复出现；owner_value 等语义引用只指向已求值结果，绝不再次遍历求值。
- 当前接口使用标准 C++17 类型，不依赖 LLVM。跨进程序列化以后另定，不直接序列化 std::variant 的内存。

## 3. 节点集合

| 分类 | 节点 |
|---|---|
| 声明 | VariableDecl、FunctionDecl、ClassDecl、TypeAliasDecl |
| 字面量 | Bool/Char/Int/Float/String/NoneLiteral、ArrayLiteral |
| 值与引用 | DeclRefExpr、ReadExpr、ConvertExpr、MaterializeTemporaryExpr、BindReferenceExpr |
| 运算 | UnaryExpr、BinaryExpr、AssignExpr、MultiAssignExpr |
| 对象操作 | CallExpr、ConstructExpr、FieldExpr、IndexExpr、StringSliceExpr |
| 控制表达式 | BlockExpr、IfExpr、MatchExpr、AwaitExpr |
| 语句 | ExprStmt、DeclStmt、WhileStmt、ForRangeStmt、ForEachStmt、ReturnStmt、BreakStmt、ContinueStmt、YieldStmt |

局部变量、形参、字段、静态字段和全局常量统一用 VariableDecl，通过 Storage 区分。self 是单独登记的合成形参，调用节点 receiver 单独提供，不混进用户 arguments。

import 保留在模块依赖表，限定名已经解析到 DeclId；没有 UnresolvedName、OverloadSet、UnknownType 节点。函数名不能当普通表达式值。

## 4. 类型、值类别与权限

Type 描述语义对象类型：void、bool、char、int、float、string、class、定长 array、编译器内部 Task/Stream。别名展开后共享规范类型，不引入 IR ptr 或机器相关大小。

引用形状放在 BindingMode/ResultMode 中，referent type 始终是对象类型；引用不是另一个 class 句柄。参数模式和返回模式由前端确定，物理传参方式由中端决定。

| Category | 含义 | 典型节点 |
|---|---|---|
| Value | 已求得的值，可能是对象句柄 | 字面量、Read、普通调用 |
| Place | 稳定或已物化的可寻址位置 | 变量、字段、数组元素 |
| Borrow | 已完成绑定的语义别名/借用结果 | BindReference、引用返回调用、切片 |
| Void | 无普通值 | none、赋值、无值块 |

Borrow 是交接时的语义分类，不强制生成独立 IR 对象；借用结果用作左值时可以直接作为 place-consuming 操作的输入。普通变量引用为 Place，即使它的声明绑定方式是 Alias，也不需要二次手动解引用。

Access 分别记录读取权限、位置写权限和对象变更权限。只读的句柄槽位与不可变的被引用对象不能合成一个 bool。具体权限由前端按语言规则给出，中端不重新解释 const 语法。

Completion 区分 MayComplete 和 NoNormalCompletion。return 终止路径不会伪装成一个 void 值用于 phi；if 分支是否能到达合流点由中端 CFG 构造确认。

未初始化与不可读权限是不同概念：前端应检查实际读取路径，不能通过将 Access.may_read 设 false 来替代确定性初始化。输出参数可以引用未初始化槽位，但不能先 Read 它。

## 5. 显式语义节点

1. 变量取值必须有 ReadExpr；引用传参使用 BindReferenceExpr，不能让中端凭 callee 名称猜测是否取地址。
2. 隐式提升也有 ConvertExpr，并标记 Implicit；float→char 分解为 float→int→char，顺序与检查语义不变。
3. 临时值绑定调用只读引用时，先 MaterializeTemporary，再 BindReference；临时有效期使用 CallExpr/ConstructExpr.call_scope 对应的 FullExpression 作用域约束，调用结束即失效，不允许逃逸。嵌套调用的 scope 按求值结构嵌套。
4. 标准库 input/format 等由 builtin 身份和参数效果说明，不通过字符串识别；异类型尾参逐项保留确定类型及绑定模式。
5. 类继承向上转换保留语义 Convert；中端决定是否存在地址调整。
6. 整数表达式仍是 Add/Negate 等语言运算。前端不用插入比较、trap 或 LLVM intrinsic；中端按语义版本生成检查。

普通数值运算和按值实参必须提供 Value；赋值目标、Read 输入以及 BindReference 输入提供 Place 或允许的 Borrow。类字段/数组访问的对象通常是已 Read 的句柄 Value；写字段不等于重新写句柄槽位。普通成员调用 receiver 是对象 Value；Format 等初始化原语的 receiver 可以是未初始化字符串的 Place，必须由 builtin 身份和效果摘要明确表达，禁止先 Read 未初始化句柄。构造实参遵循与普通调用相同的绑定规则。

## 6. 控制流、求值顺序和作用域

- BlockExpr 明确区分 statements 与 optional tail。`x;` 是 ExprStmt，`x` 尾表达式才提供块值。空语句可以省略。
- elseif 规范化为嵌套 IfExpr，保留正确块值、作用域和源位置。
- and/or 保留 BinaryExpr，操作数顺序不变，中端生成短路 CFG；不能由适配器提前执行两侧。
- MultiAssign 保留两个等长列表：先左侧地址、再右侧值、最后写回，均按列表顺序。
- Match.subject 先求值一次，后续模式按顺序惰性求值；ValuePattern 与 PredicatePattern 明确区分。同一 match 不混用两类，else 单独存放。
- break/continue 直接记录目标循环 StmtId，只允许循环；return/yield 指向所属函数 DeclId。
- ForRange 参数规范化为 start/stop/step，缺省值用合成字面量填齐。每个参数只求值一次。循环变量是独立只读值绑定。
- 循环节点作用域只覆盖迭代绑定及其体，range/iterable 的求值发生在外层。BlockExpr 自己保留块作用域。

## 7. 类、调用与构造

CallExpr.callee 必须是唯一 FunctionDecl。Virtual 指明静态选择的方法，中端根据 overrides 链计算槽位；Super 固定调用指定基类实现；Direct 用于普通函数及允许直接调用的成员；Builtin 指向明确 builtin 声明。

FunctionDecl.execution 另外区分 Sync/Async/Generator，异步不是另一种重载或虚分派方式。body 存在时必须指向 BlockExpr。声明和定义合并为同一 DeclId；源码的多处声明位置可由前端诊断信息另存。

ConstructExpr 同时给出 class_decl 和选中的 constructor。构造函数返回语义为 void，ConstructExpr 的类型是 class。显式 super 构造保留为 Super 调用，隐式生成的构造函数也必须由前端登记为 Synthesized FunctionDecl，以固定重载与合法性。

ClassDecl.members 按跨访问组的原始声明顺序保存，包含 static 成员；中端按类别筛选实例字段和虚方法。字段初值保存在 VariableDecl.initializer；不要复制进每个构造函数体，防止重复执行。构造函数体的 super 调用由中端安排在规定阶段执行且只执行一次。

## 8. 数组、字符串、字面量

FixedArrayType 保留 element 和全部正整数维度；IndexExpr 必须一次提供所有维度，结果为元素 Place；不在 AST 中计算线性偏移或字节地址。

ArrayLiteral.elements 是行主序元素序列，类型给出形状；原始嵌套字面量由前端校验形状后展平，保持元素求值顺序。字面量存储期遵循语言基线，中端不能擅自改成每次都分配或全局可写共享。

FloatLiteral 保存 IEEE binary64 位模式，保留 -0 与位模式；StringLiteral 存储解码转义后的 UTF-8 字节，允许内嵌零字节；IntLiteral 已经过范围校验。`-2147483648` 可规范化为一个合法 IntLiteral，不允许先构造越界的正 i32 字面量。

StringSlice 保留对象和左右边界以及 owner 的借用事实；中端决定视图描述符。它不等于数组切片，也不等于对字符串变量槽位取地址。

## 9. 借用与异步：需要保留的信息

BorrowFact 保存存储来源、根声明/owner、使用区域、依赖及检查状态。HeapInterior 和 View 必须保留 owner 可达性；一个裸指针不足以表达存活要求。

返回借用需要 FunctionSemanticSummary 说明可能来源的形参、静态存储或堆对象，调用点再形成具体 BorrowFact。它只是中端所需的摘要，不规定前端生命周期分析算法；不能用一个 scope 编号证明所有跨函数借用。

静态非法借用由前端拒绝。RequiresRuntimeValidation 只能在已经约定动态存活检查协议的功能配置中接受；否则中端明确报告该功能尚不支持，不悄悄生成裸地址。

异步调用的 task_owner 是最近词法 BlockExpr 的 scope；TaskType/StreamType 保留生产函数和结果/元素类型。Await 和 Yield 保留高层形式。挂起点、状态编号、捕获帧、离开块的等待与流放弃由中端生成，前端不用给出 SSA 活跃值集合。

每个函数都需要语义摘要；对 input/format 等认可输出接口，InitializeOnNormalReturn 只描述正常返回后的初始化事实，不代表调用无副作用、不分配或不 trap。本契约所有 summary 参数编号从 0 开始且只指 parameters；返回 self 来源使用 may_return_self_borrow 单独描述，并在调用点绑定 receiver 的 owner。返回堆内字段时，根对象和内部位置必须分别保留。

## 10. 尚不能伪装成已解决的事项

| 问题 | v1 处理 |
|---|---|
| 裸 &array 缺元素类型/形状 | 不给它虚构 FixedArrayType。团队选择专门化或动态描述符前，相关函数不能交付为可 lowering 的完整 AST |
| UTF-8 非 ASCII 字节与 char 值域 | 结构能保留 Index，但有关程序标记 PendingDecision，不能宣称语义已确定 |
| string 切片返回 &string 的绑定/生存期 | 结构保留 Slice 与 owner；完整可执行协议待裁决 |
| range 内部推进溢出 | 参数形态可冻结，推进与检查行为待语义裁决 |

pending_decisions 非空时，TranslationUnit 可用于评审和结构验证，但不能进入正式 lowering。节点集合与中端功能支持集合是两回事；遇到未实现功能必须给出源位置诊断。

GC 算法、任务帧 ABI、trap 符号等不写进 AST；这些在中端/运行时契约中另定。它们未定不会阻塞上述 AST 结构，但会阻塞相应功能的完整实现。

## 11. 一个交接示例

源码：

```nova
function add_one(x: int) -> int {
    let y = x + 1;
    return y;
}
```

交接后的逻辑结构：

```text
FunctionDecl add_one
  parameters: [VariableDecl x : int, binding=Value]
  result: int, mode=Value
  body: BlockExpr
    DeclStmt
      VariableDecl y : int
        initializer: BinaryExpr Add : int, category=Value
          ReadExpr : int, category=Value
            DeclRefExpr -> x : int, category=Place
          IntLiteral 1 : int, category=Value
    ReturnStmt -> add_one
      ReadExpr : int, category=Value
        DeclRefExpr -> y : int, category=Place
    tail: absent
```

AST 中不出现溢出比较或 trap 分支，中端负责为 Add 生成这些语义。

## 12. 接口验收

交付前 SemanticChecks 全部为真（不使用某项特性也应完成对应规则检查），pending_decisions 为空。标志是生产方声明，不是可代替验证的形式证明。

中端入口校验：版本兼容；所有 ID 有效且类别正确；基本树无环；声明归属与作用域一致；节点类型/类别与 payload 一致；调用实参与形参匹配；Read/Bind/Assign 输入类别正确；分支块与尾表达式规则一致；所有目标循环/函数合法；SourceSpan 有效。完整生命周期分析不在入口重复执行。

最小联合样例：算术提升、读写引用、分支值、提前 return、短路、多目标交换、循环 break/continue、数组下标、构造/super/override、字符串格式化、await/yield 各一例；无效 AST 应稳定拒绝。初期允许手工构建 AST，使前中端独立推进。

版本 major 改变表示不兼容结构或语义；minor 只允许双方明确协商的兼容扩展，不能假设未知节点可忽略。当前 v1 在共同评审前可修订，冻结后改动需同步两端。
