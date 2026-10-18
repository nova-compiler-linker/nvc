# Typed AST 到后端 IR

本实现消费单文件 AST 契约 v1，语义基线为 `nova-2.0-2026-10-15`。语言仅以 `docs/spec/` 为准，冲突优先第 2、3、4 章。中端自行实现，不复制、引入或链接 LLVM 源码/库；参考 LLVM 18 的 IR 语义。本文记录实现与跨团队协议，不修改语言规范。

## 使用入口

链接 CMake 目标 `nvc_lowering`，包含 `nvc/lowering/Pipeline.h`。调用 `compile(translationUnit, options, passNames)`，成功返回 `BackendArtifact{llvm_ir, manifest}`，失败返回公共诊断模块的 `Failure`；错误可由调用方交给中文、英文或自定义 Catalog。没有进程级诊断单例，不要求改动前端或后端接口。

需要自定义主管线时，先 `lower(unit, options)` 得到独立拥有 Context/Module 的 `LoweredModule`，运行 Pass 后调用 `emitBackendIR` 和 `emitBackendManifest`。任何 IR 改动后都应重新生成二者。前端输入始终只读。`options.symbols` 用 DeclId 明确跨模块/原生符号；原生导入必须填写，不能猜 C 函数名。

目前交付 profile 明确选择 `x86_64-unknown-linux-gnu`、64 位小端、LLVM 默认 C 调用约定、ELF。DataLayout 可为空，由这个确定的后端 profile 提供；非空必须等于 `backendDataLayout` 常量：

```
e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-f80:128-n8:16:32:64-S128
```

不接受其他 OS/布局而继续套用这套 ABI。宿主编译中端可使用 macOS/arm64；宿主与交付目标无关。`emit_entrypoint=true` 为唯一无参数、返回 int 的 Nova main 生成 C main；异步 main 通过 Runtime `run_main` 驱动。库模式不猜入口。优化 Pass 列表由调用方明确给出，目前没有宣称冻结 Nova 的 O0/O1/O2/O3 映射。

## 已落地的语义

| 范围 | 生成的低层行为 |
|---|---|
| int/char/float | i32 有符号检查运算、除零和 MIN/-1 检查；char 为 i8 无符号字节；binary64 运算和有序/无序比较；范围检查先于 FPToSI/窄化 |
| 求值和赋值 | 左到右、短路 CFG；多目标赋值先固定目标地址，再快照所有右值，最后写回 |
| 控制流 | Block、if/elseif、值/谓词 match、while、range、数组/字符串/流遍历、return/break/continue；合流使用 phi |
| 全局常量 | 独立常量求值器实施检查语义，标量/字符串/矩形数组、浮点和含字符串重定位的数组初始化 |
| 引用/视图 | 一个指针的 BorrowCell、动态存活校验、跨调用来源链；字符串切片只复制描述符，不复制缓冲区 |
| 对象 | 单继承布局、字段偏移、虚表与 override 槽复用、虚/直接/super 调用、构造期间 vptr 切换和字段初始化 |
| 数组/字符串 | 16B 描述符；row-major 动态地址计算及每维检查；内容字符串相等/不等、数组身份比较；三类数组形参 |
| async/generator | 创建入口和 resume 函数、显式任务帧、状态分派、SSA 值持久化、await/yield、重复 await、流放弃、块归属和各退出边等待 |
| 内建入口 | length、input 的显式输出效果、format/print/println 的带标签参数、类动态字符串钩子、进程退出 |

整数 add/sub/mul 先扩展到 i64，检查后再截断。除法及取余在执行危险操作前处理除零和 MIN/-1。浮点转 int 使用有限且位于 `(-2147483649,2147483648)` 的检查区间，随后向零截断，不能错误拒绝 `-2147483648.75`。不附加 fast-math、nsw、nuw、inbounds 或未经证明的别名属性。

range 的内部游标为 i64，向用户暴露的迭代值仍为 i32。这是 `wide_range_induction=true` 明确选择的 P03 实现策略，不增加末次推进 trap；关闭该选项会拒绝相应用例。其他实际影响输入且尚未裁决的规范问题仍会拒绝，不能靠删 PendingDecision 逃避联合确认。

## IR 与优化边界

输出使用 opaque `ptr`、整数 i1–i64、double、结构体/数组；包括整数/浮点算术、比较、扩展/截断/数值转换、select、phi、分支、动态字节 GEP、聚合 load/store、直接/间接调用和返回。bool/char 的调用参数及返回值带匹配的 zeroext。数据地址与堆内字段读写不假设额外对齐。没有 Nova 特有的高层 opcode 或 LLVM coroutine intrinsic 留给后端。

校验覆盖类型、操作数、调用签名/扩展属性、use-def、所属关系、CFG、phi 和支配关系。36 个 Pass 对新增指令保守处理：未知/间接调用具有内存副作用；不能把其当纯直接调用删除或跨越移动。组合测试在每个 Pass 后校验，再对优化前后运行相同结果及 trap 检查。不宣称实现 LLVM 全部指令、Pass 行为或 IR 文本解析器。

## 与后端连接

已只读核对 `origin/feat/llvm-x86_64-linux-backend` 的 `backend/include/nova/backend/CodeGen.h`、实现、CLI 与 CMake。采用其现有 `compileIRFile`/CLI 文件边界，不改它的代码，也不把 LLVM 链入中端：

```sh
cmake --preset clang-release
cmake --build --preset clang-release --parallel
build/clang-release/nvc-lower-demo --checked --manifest build/demo.json > build/demo.ll
# 在装有 LLVM 18 的 x86-64 Linux 主机上构建后端分支原样快照：
sh tools/build-backend.sh
python3 tools/backend_bridge.py --backend build/backend-llvm18/nova-llvm-backend \
  --input build/demo.ll --manifest build/demo.json --output build/demo.o
```

也可配置 `NVC_BACKEND_SOURCE_DIR=/完整路径/backend`，只把已有后端作为独立 CMake 子目录构建；中端目标仍不链接它。桥接清单 schema=1，包含 LLVM IR 版本、语义基线、Runtime ABI、目标/DataLayout、所需 Runtime 符号与物理签名、导出表、仍需链接的外部函数/全局对象、带包/模块限定名的类字段/方法布局。`ir_fingerprint_fnv1a64` 以输出 UTF-8 字节计算，检查文件配对；它不是安全签名。

当前后端只初始化 native target，要求 x86-64 Linux 构建主机及 LLVM 18。本机 macOS/arm64、LLVM 23 的交叉编译验证不能替代它的实际联调。接好可执行文件后运行：

```sh
python3 tests/lowering/check_delivery.py --generator build/clang-release/nvc-lowering-tests \
  --clang /path/to/clang++ --llvm-as /path/to/llvm-as-18 \
  --backend /path/to/nova-llvm-backend
```

该脚本为每份优化前后 IR 做官方汇编器校验、后端目标文件生成/ELF machine 检查，在 x86-64 Linux 上指定 `--backend` 时直接链接执行其目标文件；其他环境用单独的宿主目标副本验证行为。省略 `--backend` 时使用已安装的 Clang 生成 x86-64 ELF，并明确报告没有执行 LLVM 18 后端。

## 运行时交付与验收

完整协议见 [runtime-abi-v1.md](runtime-abi-v1.md)，物理声明唯一维护于 `include/nvc/runtime/ABI.h`。这是本轮授权新增的中端—Runtime v1 协议，需与 Runtime 实现一起发布。中端已生成调用、布局和状态机；生产 GC、调度器、原生实现和标准库仍归各团队。

`tests/lowering/RuntimeFixture.cpp` 只用于语义测试，不是生产 Runtime：根登记不实际做 GC；存储延迟释放；调度队列用于验证等待/恢复；input 只注入固定测试值，不解析输入；format 只是参数封装测试替身，不验证标准库的占位/解析/浮点格式化行为。不能据此宣称 GC 压力测试、I/O 符合性、原生包链接或完整 Nova 源码编译通过。

AST 契约的代码块与实现头由 `middle.contract` 自动逐字核对（忽略说明注释）。`middle.lowering` 直接构造合法/非法 Typed AST，不依赖未完成前端。`middle.delivery` 可用 `-DNVC_ENABLE_DELIVERY_TESTS=ON` 加入 CTest，要求 Python、Clang 与 llvm-as；可用 `NVC_BACKEND_EXECUTABLE` 选择实际后端。常规 Debug/Release 仍能在只有 C++17 工具链时构建。

仍需联合验收：前端真实输出/错误用例，Runtime 的 GC 与弱 owner/代际失效协议，LLVM 18 后端实际执行和原生包链接。未决输入、容量超限和不支持的目标均显式报错，不生成半合法交付件。基准测试入口与上游用例迁移要求见 [基准说明](../benchmarks/README.md)。

参考语义：[LLVM 18 LangRef](https://releases.llvm.org/18.1.8/docs/LangRef.html)、[LLVM 18 Coroutines](https://releases.llvm.org/18.1.8/docs/Coroutines.html)。状态机是本项目实现；引用资料不表示使用 LLVM 源码或 coro Pass。

## 本轮验证记录（2026-10-16）

宿主 macOS/arm64，Clang 23.1.3；未安装/运行 LLVM 18 后端。

- Debug：10/10 CTest 通过（含独立外部交付测试）。
- Release：9/9 常规 CTest 通过。
- AddressSanitizer + UndefinedBehaviorSanitizer、`-Werror`：9/9 常规 CTest 通过。
- 30 个行为程序，各生成优化前/全部36项组合后的 IR，共60份；官方 llvm-as 校验、Clang 交叉生成 x86-64 ELF、宿主副本执行与错误路径检查通过。源位置包含中文路径。
- 三个 Release benchmark 内核，逐项校验0..96全部输入，预热2轮、计时7轮，优化前后累计结果一致。结果保存在忽略目录 `build/benchmark-release/results.json`，不把本机一次测量当稳定性能结论。
- AST schema 一致性、公开 Runtime ABI 头的布局断言、清单配对/错误目标拒绝均通过；未改动后端分支。

以上不包含生产 Runtime/GC、标准库格式化/解析符合性、前端源码联编或实际 LLVM 18 后端运行；这些联合验收条件见前述说明。
