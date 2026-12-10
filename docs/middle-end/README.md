# Nova 中端

本文命令均从仓库根目录执行。仅构建中端可配置 `-DNVC_BUILD_FRONTEND=OFF`。

当前底层 IR 支持整数/浮点常量与运算、opaque ptr、聚合值与存取、动态字节地址计算、直接/间接调用、phi 和控制流，以及 use-def/支配关系/调用 ABI 校验。Typed AST lowering 位于 include/nvc/lowering/、lib/lowering/，主管线入口是 compile(unit, options, passes)。已生成检查算术/转换/索引、引用/视图、对象/虚调用/构造、数组/字符串、async/generator 状态机与结构化任务等待。具体边界、调用示例和验收说明见 [lowering.md](lowering.md)，物理协议见 [runtime-abi-v1.md](runtime-abi-v1.md)。

36 项 Pass 均已接入当前 IR 子集的首版实现。注册表与保留表逐项核对，分析、转换和实用项都有实际能力测试；另有全部 36 项组合运行的行为测试。各项实现边界见 [passes.md](passes.md)，不代表复现 LLVM 全部行为。

mem2reg 将入口块中不逃逸、非 volatile、读取前必有写入的标量栈槽提升为 SSA，支持分支、循环和重复 CFG 边；按活跃性插入 phi。不能安全提升的槽保留，不补零或 undef，包括未初始化读取、不可达使用，以及需要从不可达前驱补齐 phi 的情况。具体范围见 [passes.md](passes.md)。

全局对象支持常量求值的整数/浮点、字符串、矩形数组（含字符串重定位）及外部声明；动态全局初始化和 TLS 不在当前交付子集。内部函数的过程间变换仍按 passes.md 的受限能力实现。internalize 必须有调用方给出的完整导出表；Nova 主管线同时保留公共函数与公共全局对象。

调试记录目前为中端内存中的引用图，支持引用环、函数/指令根和无用记录清理；尚未实现 LLVM !dbg/DWARF 序列化。诊断源位置单独保存，克隆指令时保留，文本中以注释显示，不以调试记录替代运行时 trap 所需的位置参数。

交付 profile 必须显式选择 x86_64-unknown-linux-gnu / ELF，不从构建宿主推断。nvc-lower-demo 生成 LLVM 18 兼容文本与配对清单，tools/backend_bridge.py 调用现有后端；后端代码现位于 backend/，可独立构建；tools/build-backend.sh 仍可在支持的主机上构建指定提交快照。自研中端不链接 LLVM。旧的 ir/pass 示例仍是基础设施演示，不是完整 Nova 前端。

生产 Runtime、前端真实 AST 和 LLVM 18 后端实际联调须由联合环境验收；测试 Runtime 不实现生产 GC、完整标准库或输入。正式优化等级映射尚未冻结，不把全部 Pass 的登记顺序当优化等级。

基准入口见 [性能说明与图表](../benchmarks/performance.md)：三个独立参考结果内核，区分 Typed AST lowering、优化和宿主执行时间。LLVM CodeGen 的 .ll 适合回归；整程序性能优先借鉴 llvm-test-suite，迁移为 Nova 后需重新核对语义与参考输出。

开发工具链为 Clang、CMake/CTest、LLDB，要求 CMake 3.21 及以上。macOS 可通过 Homebrew 安装当前稳定版：

    brew install llvm lldb cmake

macOS 的 Clang 和 LLDB 优先采用 Homebrew 的稳定路径；也可在首次配置前设置 NVC_LLVM_ROOT 指向其他 LLVM 安装前缀。切换编译器安装后应删除对应构建目录并重新配置，避免沿用旧 CMake 缓存。工具本身使用 LLVM 不改变中端自行实现、不链接 LLVM 库的约定。

Debug 构建、测试与示例：

    cmake --preset clang-debug
    cmake --build --preset clang-debug --parallel
    ctest --preset clang-debug
    ./build/clang-debug/nvc-ir-demo
    ./build/clang-debug/nvc-mem2reg-demo --before
    ./build/clang-debug/nvc-mem2reg-demo
    ./build/clang-debug/nvc-pass-demo --list-passes
    ./build/clang-debug/nvc-pass-demo --before
    ./build/clang-debug/nvc-pass-demo
    ./build/clang-debug/nvc-pass-demo --pass dce --pass sroa --pass mem2reg --pass verify

nvc-pass-demo 使用内建 IR 示例，默认按登记顺序运行全部 36 项以验证组合；--pass 可逐项选择。它不解析外部 IR 或 Nova 源码，其默认顺序也不代表最终优化等级管线。IR 写到标准输出，逐项变换状态写到标准错误。

Release 构建与测试：

    cmake --preset clang-release
    cmake --build --preset clang-release --parallel
    ctest --preset clang-release

两个配置使用独立目录，均生成 compile_commands.json。Debug 保留调试符号和栈帧；普通中端测试超时为 30 秒，外部交付检查单独设置超时。也可通过 cmake --build --preset clang-debug --target check 构建并运行测试。构建的是宿主平台可执行的中端程序，IR 的目标配置仍由调用方显式提供。

LLDB 调试（脚本先配置并构建 Debug 目标）：

    sh tools/debug-middle.sh nvc-mem2reg-demo

进入 LLDB 后设置断点并启动：

    breakpoint set --name main
    run
    next
    frame variable
    continue

脚本还接受 nvc-ir-demo、nvc-pass-demo、nvc-ir-tests、nvc-pass-tests、nvc-optimization-tests，目标名之后的参数传给程序。可设置 LLDB 为调试器路径。自定义工具位置放在环境或未跟踪的 CMakeUserPresets.json，不提交本机绝对路径。预设和调试命令分别参考 [CMake Presets](https://cmake.org/cmake/help/latest/manual/cmake-presets.7.html) 与 [LLDB Tutorial](https://lldb.llvm.org/use/tutorial.html)。

直接使用可用 C++17 编译器检查：

    sh tools/check-middle.sh

编译器支持 AddressSanitizer/UndefinedBehaviorSanitizer 时：

    NVC_SANITIZE=1 sh tools/check-middle.sh

检查脚本运行 IR、分析/SSA、优化三组测试及三个示例。包括分支、循环、重复边、不可达块、逃逸和 volatile 的正反例；24 个确定性 CFG 的 576 组输入同时验证 mem2reg 与全部 36 项组合结果；另测循环、全局量、函数调用与可观察调用序列。测试解释器只覆盖受支持的整数 IR，不作为 Nova 语义实现。

Typed AST 示例与外部交付检查：

    ./build/clang-debug/nvc-lower-demo --checked --manifest build/demo.json > build/demo.ll
    cmake --preset clang-debug -DNVC_ENABLE_DELIVERY_TESTS=ON
    cmake --build --preset clang-debug --parallel
    ctest --preset clang-debug

外部检查需要 Python、Clang 和 llvm-as；用 NVC_BACKEND_EXECUTABLE 指向 LLVM 18 后端可执行程序时会实际调用该后端，否则明确使用已安装 Clang 生成 x86-64 ELF。宿主行为测试使用单独副本，不改交付目标。详细的 LLVM 18 环境限制和 Runtime 联合验收见 lowering.md。
