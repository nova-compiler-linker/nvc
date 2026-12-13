# 统一编译入口与 AST 交接

前端与中端共享 `nova::ast::v1::TranslationUnit`。
[前端兼容头](../../include/nova/Contract/NovaAST.h) 直接包含
[TypedAST.h](../../include/nvc/lowering/TypedAST.h)，避免在同一翻译单元重复定义类型。
结构仍由 [单文件契约](../middle-end/Nova-AST交接契约-单文件版.md) 定义，
`middle.contract` 核对 schema；本轮没有改变节点、字段或版本号。

前端原有 `nova-spec-merged-2.0-2026-10-15` 与中端 `nova-2.0-2026-10-15` 作为实现兼容别名保留；语言规范为 `docs/spec/Nova语言规范-1.0.md`。中端明确接受这两个别名，拒绝其他标识。
交付清单使用中端的规范化标识。调用过程中不改写前端 Typed AST，
语义检查完成标记、类型、ID、借用、CFG 和后端子集检查照常执行。

## C++ 接入

链接 `nvc_driver`，包含 `nvc/driver/Compiler.h`：

```cpp
nova::FrontendOptions source;
source.inputFiles = {"main.nova", "helper.nova"};
nvc::lowering::LoweringOptions options;
options.target.triple = "x86_64-unknown-linux-gnu";
options.emit_entrypoint = true;
auto result = nvc::driver::compile(source, options,
    {"mem2reg", "instcombine", "simplifycfg", "dce", "verify"});
// 成功：result.value().artifact.{llvm_ir, manifest}
// 失败：result.error()，包含阶段上下文；前端 NOVA-E-* 原始文本保留。
```

`Compilation.frontend_diagnostics` 保留成功编译时的前端提示。
前端失败不调用中端，不交付部分成功的 IR。中端独立用户继续使用
`nvc::lowering::compile` 或 `lower`，不需要链接前端或 LLVM。

## 命令行与后端交接

命令均从仓库根目录执行：

```sh
cmake --preset clang-debug
cmake --build --preset clang-debug --parallel
./build/clang-debug/nvc --target x86_64-unknown-linux-gnu --entrypoint \
  --pass mem2reg --pass instcombine --pass simplifycfg --pass dce --pass verify \
  -o build/program.ll tests/nova/gcd.nova
python3 tools/backend_bridge.py --backend /path/to/nova-llvm-backend \
  --input build/program.ll --manifest build/program.ll.json --output build/program.o
```

`--entrypoint` 要求唯一无参、返回 int 的 Nova main，并生成 C 入口适配。
多模块文件由调用者全部提供，模块名来自文件名；不自动实现包管理或原生符号猜测。
后端可执行程序使用包含 X86 目标的 LLVM 18 构建，可跨宿主生成约定的 x86-64 Linux 汇编与 ELF；运行 ELF 仍需配套目标环境。
产物中的 Runtime/标准库导入仍需对应实现才能链接。

## 验收与边界

- `compiler.interface` 检查真实前端输出、只读消费、语义基线、目标/Pass 拒绝及导出边界。
- `compiler.source-delivery` 通过 `NVC_ENABLE_DELIVERY_TESTS=ON` 启用：真实源码分别生成优化前后 IR，校验文本、x86-64 ELF、实际执行结果及带源位置的 trap。
- `NVC_BACKEND_EXECUTABLE` 指定实际 LLVM 18 后端时沿用清单桥接。未指定时明确用已安装 Clang 作兼容验证；跨宿主执行使用单独的宿主目标副本，不改变交付目标。
- 测试链接 `RuntimeFixture.cpp`，它是测试替身，不能代表生产 GC、调度器、标准库格式化或输入实现。
- 本机已安装 LLVM 18.1.8，实际后端生成汇编、组装 x86-64 ELF 及真实源码交付已验收；性能与端到端说明见 [性能说明](../benchmarks/performance.md)。
- 生产 Runtime、原生包、动态全局初始化及其他目标 profile 不在本次验收范围。

前端根目录旧契约副本仍可从原提交 `0d63a7798144ffab1c4fff4c6c44663b4bc94a26` 查阅，
不恢复重复设计文档。[前端 API 说明](handoff.md) 与 [中端 lowering](../middle-end/lowering.md) 各自描述模块边界。
