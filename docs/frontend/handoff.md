# Nova 前端—中端联调交付说明

本文档描述前端实际输出、验证方式和已知边界。合仓后的接口状态见 [AST 交接现状](contract-status.md)，已通过共享 Typed AST 接通中端，真实源码交付测试使用明确标注的测试 Runtime。

本文档只描述当前仓库中已经实现并验证的前端行为。对象布局、虚表、任务状态机、运行时 ABI 和 LLVM IR 生成不属于当前前端。

## 1. 交付范围

当前前端流水线为：

```text
SourceManager
  -> Lexer
  -> Parser
  -> Sema
  -> ContractEmitter
  -> nova::ast::v1::TranslationUnit
```

前端负责：

- 读取或接收 Nova 源码模块；
- 词法分析和语法分析；
- 名字解析、类型检查、重载选择和控制流检查；
- definite initialization、引用绑定和静态借用检查；
- async、await、generator、yield 的高层语义检查；
- 生成供中端消费的 Typed AST Contract。

前端不负责：

- 生成 LLVM IR；
- 计算对象物理布局；
- 生成虚表；
- 将 async 函数降低为状态机；
- 决定任务帧和字符串视图的具体 ABI；
- 实现运行时库。

## 2. 源码和构建前提

要求：

- C++17；
- CMake 3.20 或更高；
- 构建目录建议使用仓库根目录下的 `build/`；
- `NVC_ENABLE_WERROR` 可将前端库编译警告视为错误；当前 Clang 会报告原有的未使用字段警告，默认关闭。

配置和构建：

```bash
cmake -S . -B build/frontend -DNVC_BUILD_MIDDLE=OFF
cmake --build build/frontend -j2
```

运行前端测试：

```bash
ctest --test-dir build/frontend --output-on-failure
```

当前 CTest 套件包括：

- `lexer`
- `parser`
- `sema`
- `contract`
- `frontend_robustness`
- `frontend_fuzz`
- `integration`

## 3. 前端公共 API

入口声明位于 [include/nova/Frontend.h](../../include/nova/Frontend.h)。

### 3.1 文件输入

```cpp
nova::FrontendOptions options;
options.inputFiles = {"main.nova", "lib.nova"};
options.packageName = "main";
options.semanticBaseline = "nova-spec-merged-2.0-2026-10-15";

nova::FrontendResult result = nova::compileFrontend(options);
```

文件模块名由文件名推导：

- `/path/main.nova` 的模块名是 `main`；
- 显示路径仍保留为诊断和 Contract 源文件路径；
- 每个输入文件对应一个 Nova 模块。

### 3.2 内存输入

```cpp
std::vector<std::pair<std::string, std::string>> modules = {
    {"main.nova", "function main() -> int { return 0; }"},
};

nova::FrontendResult result =
    nova::compileFrontendFromMemory(modules, "main");
```

元组中的第一个字符串是显示路径和模块名推导来源，第二个字符串是源码内容。

### 3.3 成功和失败

成功条件：

```cpp
result.success == true
result.translationUnit.has_value() == true
```

失败条件：

```cpp
result.success == false
result.translationUnit.has_value() == false
```

失败时应读取：

- `result.diagnostics`：结构化诊断；
- `result.renderedDiagnostics`：已经渲染的诊断文本。

前端不会在语义错误时交付部分成功的 `TranslationUnit`。中端不得消费失败结果中的可选 AST。

## 4. 前端交付对象

前端成功结果中的对象类型为：

```cpp
const nova::ast::v1::TranslationUnit& tu = *result.translationUnit;
```

Contract 数据结构位于 [include/nova/Contract/NovaAST.h](../../include/nova/Contract/NovaAST.h)。

当前 Contract 版本：

```text
contract_version = {1, 0}
```

当前默认语义基线：

```text
nova-spec-merged-2.0-2026-10-15
```

`semantic_baseline` 是项目约定的语义基线字符串，不是源文件路径。

## 5. ID 和表引用规则

所有 Contract 表 ID 都是 1-based，`0` 表示 absent/invalid：

- `FileId`
- `ModuleId`
- `ScopeId`
- `TypeId`
- `DeclId`
- `ExprId`
- `StmtId`
- `BorrowId`

中端消费时必须先进行范围检查。典型访问形式如下：

```cpp
auto expr_index = expr_id.value - 1;
const auto& expr = tu.expressions.at(expr_index);
```

以下规则必须保留：

- `NodeId` 在 declaration、expression、statement 三张节点表之间全局唯一；
- 所有非 optional 的引用必须非零且在对应表范围内；
- optional 引用为空时不能当成 ID `0` 继续访问；
- 不同 `TranslationUnit` 之间不能比较数值 ID；
- 跨模块或跨包身份不能依赖数值 ID。

## 6. 源文件和源位置

`TranslationUnit.files` 保存前端注册的源文件内容。

需要注意：

- 前端会注册两个内建伪文件：`<builtin:uni>` 和 `<builtin:math>`；
- 因此用户输入文件的 `FileId` 不一定从 1 对应第一个用户文件；
- `SourceSpan.file` 必须通过 `TranslationUnit.files` 解释；
- `begin` 和 `end` 是源码字节偏移，不是 Unicode code point 索引；
- 合成节点仍具有有效源位置，通常来源于相关类或声明的范围；
- 中端不能假定所有节点都是用户直接书写的，必须检查 `NodeHeader.origin`。

## 7. Scope 和 Module

Contract 中的 Scope 类型包括：

- `Package`
- `Module`
- `Function`
- `Block`
- `Iteration`
- `FullExpression`

中端应检查：

- `Scope.parent` 形成无环父链；
- `Scope.module` 是有效 ModuleId；
- 任务所有者不能使用 `FullExpression` 作为结构化任务 owner；
- block、function、iteration 的作用域不能被合并为普通无作用域节点。

`TranslationUnit.primary_modules` 给出本次交接包中的主模块。`modules` 还可能包含内建接口模块和输入模块。

## 8. 声明、类型和函数

前端发射的声明包括：

- 变量；
- 函数；
- 类；
- 类型别名。

函数声明中需要重点消费：

- `parameters`
- `self_parameter`
- `result`
- `result_type_explicit`
- `execution`
- `linkage`
- `builtin`
- `is_constructor`
- `is_static`
- `overrides`
- `function_scope`
- `body`

执行类型：

- `Sync`
- `Async`
- `Generator`

生成器的元素类型在 `FunctionDecl.result.type` 中，且前端要求显式结果/元素类型。

普通 async 函数调用产生 `TaskType`；含有 `yield` 的 async 函数产生 `StreamType`，不应把两者混同。

类成员通过 `Decl.owner_class` 表示所属类。继承基类通过 `ClassDecl.base` 表示。

## 9. 表达式和语句消费要点

表达式的 `ExprInfo` 必须与 payload 一致：

- `type`
- `category`
- `access`
- `completion`
- `borrow`

类别包括：

- `Value`
- `Place`
- `Borrow`
- `Void`

中端不应把 `Place` 或 `Borrow` 的 `ExprInfo.type` 当作机器指针类型。它表示引用对象类型；具体地址和布局由中端/运行时决定。

### 9.1 Read

`ReadExpr` 表示已经通过前端语义检查的 place-to-value 读取。中端不应再次把它解释为普通名字查找，也不应丢弃其来源表达式。

### 9.2 Convert

前端已经完成合法转换检查并插入 `ConvertExpr`。中端应按 `ConversionKind` 生成转换，不要再次进行隐式提升决策。

支持的转换种类包括：

- `CharToInt`
- `IntToFloat`
- `FloatToInt`
- `IntToChar`
- `DerivedToBase`

### 9.3 Block、If 和 Match

- 函数体是 `BlockExpr`；
- `IfExpr.then_block` 必须指向 BlockExpr；
- `IfExpr.else_branch` 可以指向 BlockExpr 或嵌套 IfExpr；
- `MatchArm.body` 是 BlockExpr；
- block 的 `tail` 是 optional；
- 表达式 block 的 tail 决定其值和 completion；
- 语句 block 通常为 Void。

### 9.4 循环跳转

`BreakStmt.loop` 和 `ContinueStmt.loop` 指向目标循环的 `StmtId`。

中端必须使用该 ID，而不能根据源码位置或最近遍历到的循环重新推断目标。

### 9.5 多目标赋值

`MultiAssignExpr` 保留独立的 `targets` 和 `values` 列表。每个表达式引用都是独立节点，不能因为两个位置源码相同就合并求值。

## 10. Call 和 dispatch

`CallExpr` 保存：

- 精确的 `callee` FunctionDecl；
- `dispatch`；
- `call_scope`；
- optional `receiver`；
- `receiver_effect`；
- 参数表达式、绑定模式和参数效果；
- async 调用的 optional `task_owner`。

dispatch 类型：

- `Direct`
- `Virtual`
- `Super`
- `Builtin`

重要规则：

- 普通函数调用不能由中端重新做 overload 选择；
- `Virtual` 调用不能被当成静态直接调用；
- `Super` 调用不能被改成普通虚调用；
- `Builtin` 调用仍然通过 `callee` 标识具体函数声明；
- `super.__constructor__` 是 `Super` dispatch；
- receiver 和参数的求值顺序应保持 AST 顺序。

`length` 属性和 `length()` 方法已经规范化为 builtin Call：

- string：`BuiltinOperation::StringLength`
- array：`BuiltinOperation::ArrayLength`

## 11. 参数效果和初始化

参数效果在 `CallArgument.effect` 和 `CallExpr.receiver_effect` 中传递。

可能的效果包括：

- `None`
- `Read`
- `Write`
- `ReadWrite`
- `InitializeOnNormalReturn`
- `InitializeOnTrueReturn`

使用规则：

- `input(...)` 的输出参数在正常返回后初始化；
- `input_int(...)` 和 `input_float(...)` 的输出参数只有在 true 返回路径初始化；
- 条件初始化不能被当作无条件初始化；
- 中端应按效果更新自己的初始化状态，而不是重新猜测库函数行为。

## 12. Borrow、引用和字符串切片

Contract 中的借用事实保存：

- 来源种类；
- root declaration；
- owner value；
- 使用区域；
- 借用依赖；
- lifetime check。

字符串切片使用 `StringSliceExpr` 和 Borrow 信息表达。它不是普通字符串复制：

- 必须保留 owner；
- 必须保留切片 begin/end 表达式；
- 不能将视图转换为普通可写字符串；
- 再索引和再切片仍然使用视图来源。

可写引用、只读引用、调用期只读别名通过 `BindingMode` 区分。

当前前端会登记实际使用到的部分待定接口事项，例如 String View ABI 或 async borrow lifetime。中端接收 `pending_decisions` 非空时，应按项目约定停止正式 lowering，不能静默忽略。

## 13. Async、Await 和 Generator

普通 async 函数：

- FunctionDecl.execution 为 `Async`；
- 调用结果类型为 `TaskType`；
- 调用需要 `task_owner`；
- `task_owner` 是最近的源码词法 Block scope。

含 `yield` 的 async generator：

- FunctionDecl.execution 为 `Generator`；
- 调用结果类型为 `StreamType`；
- 不使用普通 async task owner 语义；
- `YieldStmt` 是语句节点，不是表达式节点；
- generator 元素类型必须显式声明。

`AwaitExpr.task` 必须引用 TaskType 表达式。前端不把 await 降低为状态机；暂停、恢复、任务帧和调度由中端实现。

## 14. 数组

固定数组使用 `FixedArrayType`：

- `element` 是叶子元素类型；
- `dimensions` 保存完整形状；
- 数组元素不能再次是数组类型；
- 多维嵌套字面量在前端检查矩形形状并按行主序展平。

数组参数使用 `ArrayParameterType`：

- 有 `element` 表示 `array[T]`；
- 没有 `element` 表示擦除元素类型的裸 `array` 参数；
- 裸数组参数不能被前端当作普通可索引数组；
- 中端不能凭空恢复裸数组的元素类型或维度。

数组具体的运行时 shape 传递和 ABI 仍属于接口设计范围。

## 15. Pending decisions

当前交接契约定义的待定事项包括：

- Array shape protocol；
- String view ABI；
- Range advance overflow；
- Array literal storage；
- Async borrow lifetime；
- Binary64 precision text；
- Array overload mangling；
- Runtime boundary。

前端只登记实际影响当前 TranslationUnit 的事项。中端目前不应把 `pending_decisions` 当作可忽略注释；如果当前 lowering 不支持对应事项，应明确拒绝该交接包并报告接口能力不足。

## 16. 中端建议的消费顺序

建议入口顺序：

1. 检查 Contract 版本、语义基线和支持能力；
2. 检查所有表 ID 范围；
3. 检查 NodeId 唯一性和 SourceSpan；
4. 检查 Scope 父链和 Module 归属；
5. 检查声明、类型、函数体和类 owner；
6. 检查表达式/语句 payload 的递归引用；
7. 检查 ExprInfo 与 payload 的类别、类型和 completion；
8. 检查 Call、dispatch、参数效果和 async owner；
9. 检查 borrow facts 和 owner；
10. 检查 pending decisions 和中端支持能力；
11. 所有检查通过后才进入正式 lowering。

前端已经完成名字解析、重载选择和语言层面的主要数据流检查。中端入口仍应拒绝结构上自相矛盾的 Contract，但不需要重新实现整个前端语义分析。

## 17. 联调验收建议

中端联调至少应使用以下已有样例：

- [tests/nova/async_demo.nova](../../tests/nova/async_demo.nova)
- [tests/nova/inherit.nova](../../tests/nova/inherit.nova)
- [tests/nova/point.nova](../../tests/nova/point.nova)
- [tests/nova/refs.nova](../../tests/nova/refs.nova)
- [tests/nova/sort.nova](../../tests/nova/sort.nova)
- [tests/nova/multi_mod.nova](../../tests/nova/multi_mod.nova)
- [tests/nova/lib_mod.nova](../../tests/nova/lib_mod.nova)

建议额外确认：

- 混合 int/float 是否只按 Contract 中的 Convert 执行一次；
- 多目标赋值是否保持目标和 RHS 的独立求值；
- `break`/`continue` 是否跳转到 Contract 指定的循环；
- `Super`、`Virtual`、`Direct` dispatch 是否区分；
- `input` 和条件输入的初始化效果是否正确；
- string slice 是否保留 owner 和只读语义；
- async task owner 是否使用 Block scope；
- generator 是否按 Stream 而不是 Task 处理；
- pending decision 是否按中端能力显式处理。

## 18. 当前明确限制

以下能力不应被误认为已经由前端交付：

- 完整中端 lowering；
- LLVM IR；
- 目标平台 ABI；
- 类对象布局；
- 虚表布局；
- GC 或引用计数策略；
- async 状态机；
- Task/Stream 运行时；
- 字符串视图的具体二进制布局；
- 数组 shape 的具体运行时传输协议；
- 独立的 Contract Validator。

这些事项需要中端、运行时和前端共同确认，不能仅根据前端测试通过就宣称已经完成。

## 19. 鲁棒性验证

仓库包含确定性的 `frontend_fuzz` 回归套件。它会生成 500 个受界限的
Nova 程序，并对有效种子程序执行系统性变异，同时检查失败编译不会保留
部分 `TranslationUnit`。

如需执行内存安全验证，请使用独立构建目录：

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug \
  -DNVC_BUILD_MIDDLE=OFF -DNVC_ENABLE_SANITIZERS=ON
cmake --build build-asan -j2
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
UBSAN_OPTIONS=halt_on_error=1 \
ctest --test-dir build-asan --output-on-failure
```

`NVC_ENABLE_SANITIZERS` 会为前端库、驱动和测试程序启用 AddressSanitizer
与 UndefinedBehaviorSanitizer。该构建与普通构建分离，不会改变中端联调时
的常规构建命令。
