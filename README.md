<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="assets/brand/svg/nova-readme-dark.svg">
    <source media="(prefers-color-scheme: light)" srcset="assets/brand/svg/nova-readme-light.svg">
    <img alt="Nova — The Nova compiler. C++17 · Custom IR · LLVM 18 backend. Active development." src="assets/brand/svg/nova-readme-light.svg" width="100%">
  </picture>
</p>

<p align="center">
  <strong>Nova 编译器 · NVC</strong><br>
  C++17 实现 · 自研中间表示与优化 · 可选 LLVM 18 后端
</p>

<p align="center">
  <a href="#快速开始">快速开始</a> ·
  <a href="docs/README.md">项目文档</a> ·
  <a href="docs/spec/README.md">语言规范</a> ·
  <a href="docs/benchmarks/end-to-end.md">Benchmark</a> ·
  <a href="docs/brand/README.md">视觉资产</a> ·
  <a href="LICENSE">Apache 2.0</a>
</p>

## 从 Nova 源码到目标交付

NVC 是 Nova 语言的编译器项目。前端、中端与 LLVM 18 后端已合并到同一仓库；统一 `nvc` 入口可将真实 Nova 源码编译为 LLVM IR 与配对交付清单，各模块也保留独立入口。

前端完成语义分析后，中端负责类型映射、语义 lowering、检查、优化与交付验证，后端负责约定子集的目标代码生成。自研中端采用 C++17 与标准库，不引入或链接 LLVM 库；LLVM 依赖仅用于可选后端。

**当前阶段：积极开发，正在进行集成验收与真实源码 Benchmark。** LLVM 18 实际汇编交付已验收；`runtime/` 提供首版 production-side Runtime（GC、格式化 I/O、调度器），但完整标准库、`nvld`/`nvp` 和正式发布仍未完成，当前不是稳定发布版。

| 模块 | 当前入口与范围 | 详细说明 |
| --- | --- | --- |
| 前端 | Nova 源码、语义分析与 Typed AST | [前端交付](docs/frontend/handoff.md) |
| 中端 | 自研 IR、语义 lowering、36 项 Pass 的当前子集实现、交付验证 | [构建与能力](docs/middle-end/README.md) · [Pass 范围](docs/middle-end/passes.md) |
| 后端 | LLVM 18 IR → x86-64 Linux ELF 目标文件或汇编 | [后端构建](docs/backend/README.zh-CN.md) |
| 公共诊断 | UTF-8 源位置、诊断编号、中英语言包与输出器 | [诊断 API](docs/diagnostics/README.md) |
| Runtime | 首版 `nova_runtime`：非移动 mark-sweep GC、`{}` 格式化、`input` 解析、借用、协作式任务/流 | [runtime/README.md](runtime/README.md) |
| Benchmark | Typed AST 与真实源码内核，先核对参考结果再计时 | [运行与测量边界](docs/benchmarks/README.md) |

## 快速开始

默认构建前端、自研中端与公共诊断模块。需要 **Clang、CMake ≥ 3.21**；命令均在仓库根目录执行。

```sh
cmake --preset clang-debug
cmake --build --preset clang-debug --parallel
ctest --preset clang-debug
```

Release 构建同样运行测试：

```sh
cmake --preset clang-release
cmake --build --preset clang-release --parallel
ctest --preset clang-release
```

| 配置 | 作用 |
| --- | --- |
| `NVC_BUILD_FRONTEND` / `NVC_BUILD_MIDDLE` | 默认开启，可分别关闭 |
| `NVC_BUILD_BACKEND` | 默认关闭，启用需要 LLVM 18 开发环境 |
| `BUILD_TESTING=OFF` | 关闭测试 |
| `NVC_BUILD_TESTS=OFF` | 只关闭前端测试 |
| `NVC_LLVM_ROOT` | 选择自定义 Clang 工具链安装 |

Debug 用于源码调试，Release 用于性能测量。构建宿主与生成 IR 的目标配置分别指定。

## 编译 Nova 源码

构建后可用仓库内的 GCD 程序验证源码入口：

```sh
./build/clang-debug/nvc --target x86_64-unknown-linux-gnu --entrypoint \
  --pass mem2reg --pass instcombine --pass simplifycfg --pass dce --pass verify \
  -o build/program.ll tests/nova/gcd.nova
```

输出 `build/program.ll` 与按指纹配对的 `build/program.ll.json`。目标必须显式提供；省略 `--entrypoint` 则输出库，不指定 Pass 则保留未优化 IR。

当前驱动输出 IR 与交付清单，不自动链接；生产 Runtime 位于 `runtime/`，由调用方显式链接。后端文件交接使用 [backend_bridge.py](tools/backend_bridge.py)，入口和边界见 [统一编译入口与 AST 交接](docs/frontend/contract-status.md)。

### 可选：构建 LLVM 18 后端

准备包含 X86 目标的 LLVM 18 开发环境后执行；可跨宿主生成 x86-64 Linux 汇编与 ELF：

```sh
cmake -S backend -B build/backend -DCMAKE_BUILD_TYPE=Release \
  -DLLVM_CONFIG_EXECUTABLE=/path/to/llvm-18/bin/llvm-config
cmake --build build/backend --parallel
ctest --test-dir build/backend --output-on-failure
```

后端的 Linux 链接运行测试需配套 x86-64 Linux 环境；跨宿主汇编交付由下述联合脚本验收。

也可在统一入口配置 `-DNVC_BUILD_BACKEND=ON`。后端依赖仅链接到后端目标。当前显式交付 profile 为 `x86_64-unknown-linux-gnu` / ELF，Runtime 协议为 `nova-runtime-v1`；不能由宿主推断或静默替换目标布局。

[后端使用说明](docs/backend/README.zh-CN.md) · [English](docs/backend/README.md) · [交接接口](docs/backend/interface.zh-CN.md) · [Runtime ABI](docs/middle-end/runtime-abi-v1.md)

## Benchmark：先验证结果，再比较性能

正式 benchmark 覆盖 **真实 Nova 源码 → 前端 → 中端优化 → 项目 LLVM 18 后端 → x86-64 Linux 汇编**，提供 `range_sum`、`branch_chain`、`call_chain` 三个确定性内核。

准备独立 LLVM 18 安装目录后，可一次构建、运行联合测试并采样：

```sh
NVC_LLVM18_ROOT=/path/to/llvm-18 sh tools/check-source-to-assembly.sh
```

macOS 可先安装 `llvm@18`，将上述路径替换为 `$(brew --prefix llvm@18)`。不会替换默认编译器。

默认预热 2 次、采样 7 次；完整 CLI 编译计时包含启动、读写和清单校验。优化前后保存 `.nova`、IR、清单和 `.s`，校验汇编组装后的 ELF、导出符号与指令流；独立宿主副本核对输入 0..96 的参考结果。

完整标准库、`nvld`/`nvp` 与正式发布另行验收；当前 Runtime 的首版能力与限制见 [runtime/README.md](runtime/README.md)。原有分阶段/宿主兼容测量保留在 `benchmarks/components.py`，与正式端到端结果分别报告。

[完整复现方式](docs/benchmarks/end-to-end.md) · [LLVM 18 端到端实测](docs/benchmarks/end-to-end-results.md) · [组件基准](docs/benchmarks/README.md)

与 Clang/GCC 的同算法编译与运行速度对比见 [编译器对比基准](docs/benchmarks/compiler-comparison.md)；优化实施与复测结果见 [编译性能优化报告](docs/benchmarks/compiler-optimization.md)。

## 文档与代码导航

| 位置 | 内容 |
| --- | --- |
| [`include/nova/`](include/nova/) · [`src/`](src/) | 前端接口与实现 |
| [`include/nvc/`](include/nvc/) · [`lib/`](lib/) | 自研 IR、中端、lowering 与统一驱动 |
| [`backend/`](backend/) | LLVM 18 代码生成后端 |
| [`diagnostics/`](diagnostics/) | 公共诊断模块 |
| [`tests/`](tests/) | 模块回归、语义行为与集成交付测试 |
| [`benchmarks/`](benchmarks/) | 基准驱动与参考结果核验 |
| [`tools/`](tools/) | 独立验证驱动与开发工具 |
| [`assets/brand/`](assets/brand/) | SVG 母版、PNG、favicon 与参考原图 |

[文档索引](docs/README.md) · [语言规范](docs/spec/README.md) · [AST 单文件契约](docs/middle-end/Nova-AST交接契约-单文件版.md) · [lowering](docs/middle-end/lowering.md)

语言规则唯一实施来源是 `docs/spec/`；冲突时优先语言第 2、3、4 章。AST 契约是派生接口草案。各模块测试、外部工具兼容检查与整条编译链验收分别记录，不互相替代。

## Nova 视觉资产

以蓝色折带 N 与小写 nova 为核心，提供彩色、黑色、白色、平面三色、无文字图标、横向与纵向组合及独立字标。README 封面自动适配浅深色主题，所有图片随仓库存放。

[视觉使用规范](docs/brand/README.md) · [本地预览页](docs/brand/index.html) · [SVG](assets/brand/svg/) · [PNG](assets/brand/png/) · [资产清单](assets/brand/manifest.json)

## 参与开发

当前集成工作使用临时 `merge` 分支。请保留工作区已有修改；提交前运行与改动对应的测试，区分已实现内容、设计接口与尚未支持的功能。项目协作边界见 [AGENTS.md](AGENTS.md)。

<details>
<summary>集成来源与合并历史</summary>

当前分支通过普通合并保留三方原提交，固定输入为：

- 前端：`0d63a7798144ffab1c4fff4c6c44663b4bc94a26`。
- 中端：`40b0b497ae8f64ffc92efcbbbb052dccdba77449`。
- 后端：`2a233a24b045cb64333bfd9145ce601bbe5b68cb`。

后续纳入主分支时继续使用普通合并，保留全部原提交和合并节点。

</details>

## 许可证

项目原创代码、文档与本次重绘的视觉资产采用 [Apache License 2.0](LICENSE)，归属说明见 [NOTICE](NOTICE)。第三方材料保留各自的许可证与来源说明，包括 [LLVM 上游测试材料](backend/tests/upstream/README.md)及其[许可证](backend/tests/upstream/LLVM-LICENSE.txt)。

### CI 与二进制发布

[CI 状态](https://github.com/nova-compiler-linker/nvc/actions/workflows/ci.yml) · [下载 Release](https://github.com/nova-compiler-linker/nvc/releases) · [平台、用法与验证范围](docs/releases.md)

NVC 与 NVLD 的真实 ABI 记录交接见 [编译器交接](docs/compiler-nvld.md)。
