# 公共诊断模块

`diagnostics/` 代码目录可整体复制到前端、后端或主管线工程。核心是独立的 C++17 静态库 `nvc::diagnostics`，不依赖 AST、自研 IR、LLVM、系统 locale 或第三方库。诊断的检测、返回传播、语言翻译和输出分别处理；调用方决定在哪里终止编译和打印。

设计参考 [Clang 诊断体系](https://clang.llvm.org/docs/InternalsManual.html#the-diagnostics-subsystem)：稳定编号与模板注册、带参数的诊断构造、独立源码管理和可替换 Consumer。这里是独立实现，未复制、引入或链接 Clang/LLVM 源码。它提供相同方向的基础接口和显示风格，不声称完整复现 Clang 的所有格式化语法和语言专用诊断。

## 目录与构建

下表路径相对于仓库的 `diagnostics/` 目录；命令在仓库根目录执行。

| 路径 | 用途 |
|---|---|
| `include/nvc/diagnostics/Diagnostics.h` | 独立公共 API |
| `include/nvc/diagnostics/Diagnostics.def` | 基础诊断宏表 |
| `include/nvc/diagnostics/VerifierMessages.def` | 现有校验器具体错误的只读适配表 |
| `src/Diagnostics.cpp` | 源码、模板、语言包、输出器和管线包装 |
| `locales/en-US.lang`、`locales/zh-CN.lang` | 可替换的 UTF-8 语言包 |
| `include/nvc/diagnostics/MiddleEnd.h`、`adapters/` | 可选中端适配，不进入核心依赖 |
| `examples/`、`tests/` | 可运行示例、核心与适配验收 |

在项目根目录使用现有 Debug/Release 预设即可构建和测试。完整项目的 `check` 目标包含诊断测试。也可以只构建 `diagnostics/`：

```sh
cmake -S diagnostics -B build/diagnostics-only -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Debug
cmake --build build/diagnostics-only --parallel
ctest --test-dir build/diagnostics-only --output-on-failure
./build/diagnostics-only/nvc-diagnostics-demo --lang diagnostics/locales/zh-CN.lang
./build/diagnostics-only/nvc-diagnostics-demo --lang diagnostics/locales/en-US.lang --json
```

示例故意构造一个类型错误，退出码为 **1**；参数或语言包错误为 2。它不包含 Nova 解析器，也不定义新的 Nova 语法。主管线应在自己的参数层解析 `--diagnostic-language` 等选项，再传入 Catalog；公共库不修改全局 locale，不读取环境变量，不启动进程。

其他工程接入：

```cmake
add_subdirectory(path/to/diagnostics)
target_link_libraries(your_driver PRIVATE nvc::diagnostics)
```

只有父工程已存在 `nvc_middle` 目标时才提供 `nvc::diagnostics_middle`，核心单独构建不包含中端适配。生产消费者只需链接库，不必运行示例和测试；可用 `-DBUILD_TESTING=OFF` 关闭测试。

## 最小调用

```cpp
#include "nvc/diagnostics/Diagnostics.h"
#include <fstream>
#include <iostream>
using namespace nvc::diagnostics;

Registry registry;
registry.add({"frontend.bad_conversion", Level::Error, "type-check", "",
              "cannot convert '%0' to '%1'"});
SourceManager sources;
auto file = sources.addBuffer("包/模块.nova", source_utf8);
auto point = sources.resolve(sources.location(file, line, byte_column));
std::ifstream input("diagnostics/locales/zh-CN.lang", std::ios::binary);
if (!input) throw std::runtime_error("cannot open language pack");
auto catalog = Catalog::load(input);
TextConsumer output(std::cerr, {}, std::move(catalog));
Engine engine(output);
DiagnosticBuilder diagnostic(registry.get("frontend.bad_conversion"), point);
diagnostic << actual_type << expected_type;
engine.emit(diagnostic.build());
```

自定义错误的中文翻译在语言包中增加：

```text
frontend.bad_conversion=无法将“%0”转换为“%1”
```

`Registry::add()` 拒绝重复编号、无效格式和无效 warning group。每个团队使用自己的编号前缀。编号和类别用于程序判断，不能由当前语言反向识别错误。诊断模板支持 `%0`、`%1` 等多位参数编号与 `%%`；参数内容中的 `%` 不会再次被解释。没有实现 Clang 的 `%select`、`%plural` 和类型系统专用格式符。

团队也可维护自己的 `.def` 宏表，不必修改公共表：

```cpp
#define NVC_DIAGNOSTIC(symbol, level, category, group, format) \
  registry.add({#symbol, Level::level, category, group, format});
#include "FrontendDiagnostics.def"
#undef NVC_DIAGNOSTIC
```

`FrontendDiagnostics.def` 的一行例如：

```cpp
NVC_DIAGNOSTIC(fe_unknown_name, Error, "name-lookup", "", "unknown name '%0'")
```

宏只登记描述，不替团队实现语义检查。真实触发条件仍由所属阶段判断。

## UTF-8 与语言包

语言包是普通 UTF-8 `key=value` 文件。键为稳定的 ASCII 编号（字母、数字、下划线、点、短横线）；值支持任意有效 UTF-8，包括中文包名和类型名。第一行可带 BOM；支持 LF/CRLF、空行、以 `#` 开始的注释，以及 `\n`、`\r`、`\t`、`\\` 转义。值内的 `=` 保持原样。重复键、无效 UTF-8、无效转义和无效模板会明确报错，不能静默覆盖。

未提供语言包或缺少某个键时使用调用方登记的英文模板。译文可调整参数顺序，也可重复某个参数，但不能删除或增加参数编号；不匹配会在使用该模板时抛出配置错误。语言包应作为受版本控制的编译器资源部署，调用方负责提供路径；库不会依赖当前工作目录寻找文件。可以直接使用 `Catalog::add()` 从其他资源系统提供翻译。

所有文本输出项目均可配置：主错误、关联 note、严重级别、阶段/Pass/函数/模块上下文及修复提示。通过 `.note(DiagnosticBuilder(note_definition).build())` 添加可翻译的关联说明；`.note(string, position)` 则保留已有外部文本，不自动翻译。现有校验器的 33 条具体错误均有独立映射和中英译文；未来新增但尚未映射的旧错误使用分类错误并保留原始详情。

`JsonConsumer(output, catalog)` 同样翻译 `message` 和 note；JSON 的 `id`、`level`、`category`、字段名及源位置保持稳定，调用方无需根据中文或英文正文判断失败。第三方只返回整段错误文本时，其文本原样作为参数保留；应逐步将这类生产者改为稳定编号加结构化参数，才能翻译内部细节。

文件名、包名、函数名、参数内容和源码均使用 UTF-8 字符串，不受英文编号命名规则限制。SourceManager 的 offset 从 0 开始，行列从 1 开始，列和 offset 都按 **UTF-8 字节**计算；JSON 输出的 column 同样是字节列。对接使用 UTF-16、Unicode 字符列的编辑器时，转换在编辑器适配层进行，不能直接混用。

终端渲染将制表符展开，按常见 CJK 双宽字符和基本组合字符计算标记宽度。无效源字节和控制字符以转义形式显示，JSON 无效 UTF-8 字节转义为 `\u00xx`；不将控制符当终端命令。首版宽度规则不是完整 Unicode grapheme/UAX/East Asian Width 数据库，不保证所有 emoji 组合、复杂文字和终端宽度设置完全一致。

## 源位置、关联说明与修复

`SourceManager::addBuffer(path, text)` 注册不可变的源码快照，同一路径重复注册会拒绝。库不自行读取文件，避免文件变动影响已生成的报错；每次编译任务使用独立 SourceManager。编译器驱动负责读取源码并传入，不需要各阶段重复读磁盘。

`location(file, line, column)` 与 `resolve()` 校验边界；空文件、空行、末尾换行、CRLF 和 EOF 位置都有确定行为。范围是同一文件内的半开区间 `[begin, end)`，不能倒序或跨文件。`resolveRange()` 转换范围，`.range()` 添加标记，`.fix()` 支持插入、替换和删除建议，**不会修改源码**。

诊断持有文件名、源码行和所有文案参数的副本；生成后无需保持 AST、IR、SourceManager 或 Registry 存活。已有 IR 诊断里的裸指针必须在模块仍存活时交给适配器转换。没有源码映射时，只显示已知的文件/行列及上下文，不以 IR 行号伪装 Nova 源码位置。对应源码快照不匹配时省略代码行并增加 note。

文本输出包含 `文件:行:字节列: 严重级别: 消息 [编号, 类别, warning group]`、源码行、`^`/`~`、notes、fix-its 和由内到外的上下文。首版展示主位置所在源码行；多行范围的完整坐标仍保留在 JSON 中。fix-it 以说明与范围标记呈现，未实现 Clang 的所有插入排版、include 栈、宏展开链和模板实例化诊断。

## 逐层传播与 Pass 注册

`Result<T>` 表达成功值或拥有诊断数据的 `Failure`，包含 `Result<void>`。调用方检查失败，补充上下文后直接返回，最外层只输出一次。`[[nodiscard]]` 提醒检查结果。`DiagnosticBuilder` 析构不打印、不抛出错误；必须显式 `.build()`，避免中途构造或栈展开时意外输出。

```cpp
PipelineBuilder pipeline(registry);
pipeline.addStage("lowering", [&]() -> Result<void> {
  auto result = lower_typed_ast(); // 接入方自己的 Result<T> 接口
  if (!result) {
    result.error().addContext({"function", function_name, function_position});
    return std::move(result.error());
  }
  return {};
});
pipeline.addLegacyStage("old-pass", [&] { existing_throwing_api(); });
auto result = pipeline.run();
if (!result) engine.emit(result.error());
return engine.hasError() ? 1 : 0;
```

`PipelineBuilder` 是诊断侧的包装器，不替代已有 PassManager。一个 stage 可以是前端、单个 Pass、整个后端调用或嵌套管线。失败立即停止后续阶段，并增加当前 stage 上下文。已有抛出 `std::exception` 的接口可用 `addLegacyStage` 接入；异常作为明确的 `unhandled_exception` 基础设施错误报告，不冒充某种已经诊断出的语言错误。`std::bad_alloc` 和非标准异常仍向调用方传播。它不是崩溃恢复器，不捕获信号，不保证错误发生前的修改回滚。

`Engine` 支持 warning group 忽略/提升、全局 warnings-as-errors、错误计数和 error limit。显式组级 `Warning` 可覆盖全局提升。普通 error 不由公共库擅自终止进程，fatal 停止该 Engine 接收后续诊断；超过限额时追加一个 fatal。计数包含该 fatal，关联 note 不计为新的 error。零限额表示不限。

Consumer 由调用方拥有，必须活到 Engine 使用结束。Engine 与 PipelineBuilder 不含全局状态；它们及捕获的引用适合由一个编译任务/线程独立拥有，不保证同一个实例的并发访问安全。Consumer 的 I/O 或配置异常会向调用方传播，不在析构中吞掉；主管线负责报告资源配置失败。Result、Failure 和已构建 Diagnostic 可以移动转交。

## 现有中端接入

```cpp
#include "nvc/diagnostics/MiddleEnd.h"
PipelineBuilder pipeline(registry);
addMiddlePass(pipeline, module, "dce", registry, sources);
addMiddlePass(pipeline, module, "mem2reg", registry, sources);
addMiddlePass(pipeline, module, "verify", registry, sources);
auto result = pipeline.run();
if (!result) engine.emit(result.error());
```

此处链接 `nvc::diagnostics_middle`。适配器先转换全部输入校验错误，不再只取第一条；能从指令读到源码位置时附源码，其他错误附模块、函数和基本块编号。单个 Pass 仍通过现有 PassManager 执行，自带校验行为保持；异常后能取得的结构化校验错误优先返回，否则保留异常。每次单独调用 PassManager 会重新建立分析缓存，不复用其他 Pass 的缓存；它是优先保持原 API 的接入方式。

`internalize` 仍要求显式完整导出表：将 `vector<string>` 作为 `addMiddlePass` 最后一个参数提供，省略不代表默认入口。所有被闭包引用的 module、registry、sources 必须存活到 `run()` 完成。无需修改任何现有优化实现，也不改变现有三个示例的默认行为。

## 已有后端接入位置

已只读检查 `origin/feat/llvm-x86_64-linux-backend` 的公开头文件和集成说明，未 checkout、修改或向该分支提交内容。它的公开接口 `nova::backend::compileIRFile` / `emitModuleToFile` 返回 `llvm::Error`；当前主分支中端不引入其 LLVM 依赖。

主管线若本身已经链接该后端，可在自己的桥接文件中使用：

```cpp
// 仅放在已经依赖后端及 LLVM 的主管线桥接文件；不属于公共诊断库。
pipeline.addStage("backend", [&]() -> Result<void> {
  if (auto error = nova::backend::compileIRFile(input_path, output_path, options)) {
    DiagnosticBuilder diagnostic(registry.get(id::external_failure), known_position);
    diagnostic << llvm::toString(std::move(error)); // 在桥接层消费 llvm::Error
    return Failure(diagnostic.build());
  }
  return {};
});
```

若走独立后端进程，则由主管线已有进程管理器取得退出码和 stderr；非零退出时将 stderr 作为 `external_failure` 参数返回。不在核心中实现 shell、重新解析英文错误文本、猜测 Nova 行列或处理目标平台。若后端将来提供结构化诊断回调，只需新增 Consumer/转换器，不改核心协议。

这两条是根据实际公开接口编写的接入说明；本轮不链接、构建或运行另一分支的后端，不能把桥接示意声称为端到端集成验收。

## 验证范围

核心测试覆盖源位置边界、EOF/CRLF、UTF-8 中文文件名与内容、tab/CJK 标记、失效对象后的诊断快照、注册拒绝、参数重复/重排、宏表扩展、notes/fix-its、控制字符、JSON 转义、warning/error 限额、嵌套传播与短路、旧接口异常、move-only Result、中英切换、定制语言包及畸形包拒绝。中端适配测试覆盖具体错误中文翻译、原始源位置、不匹配快照、模块销毁后的诊断、多错误返回、Pass 成功/拒绝和显式导出表。
