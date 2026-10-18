# Nova 源码到汇编的端到端 benchmark

正式编译 benchmark 的终点是实际 LLVM 18 后端生成的 x86-64 Linux 汇编：

```text
.nova → nvc（前端 + 中端优化 + 校验）→ .ll + 配对清单
      → backend_bridge → nova-llvm-backend（LLVM 18）→ .s
```

`benchmarks/end_to_end.py` 对这条完整 CLI 链路计时，不用 Clang IR codegen 替代项目后端。
显式目标固定为 `x86_64-unknown-linux-gnu` / ELF，Runtime ABI 为 `nova-runtime-v1`。
LLVM 仅链接进独立后端，中端继续自行实现 IR 与 Pass。

## 环境与运行

需要包含 X86 目标的 LLVM 18.1.8、Clang/CMake、Python 3。macOS 可安装独立版本，
不改变默认编译器：

```sh
brew install llvm@18
cmake --preset clang-release
cmake --build --preset clang-release --parallel
cmake -S backend -B build/backend-llvm18 -DCMAKE_BUILD_TYPE=Release \
  -DLLVM_CONFIG_EXECUTABLE="$(brew --prefix llvm@18)/bin/llvm-config"
cmake --build build/backend-llvm18 --parallel
python3 benchmarks/run.py --compiler build/clang-release/nvc \
  --backend build/backend-llvm18/nova-llvm-backend \
  --llvm-bin "$(brew --prefix llvm@18)/bin" --host-clang clang++ \
  --output build/benchmark-end-to-end --iterations 7 --warmup 2 --size 32 --calls 10000
```

也可用单一验收脚本构建前中后端、运行跨宿主后端语料与完整联合测试，再运行端到端 benchmark：

```sh
NVC_LLVM18_ROOT="$(brew --prefix llvm@18)" sh tools/check-source-to-assembly.sh
```

脚本本身不安装工具；Linux 将 `NVC_LLVM18_ROOT` 设置为相应安装目录，命令不依赖 Homebrew。
后端显式初始化 X86 目标，不以构建宿主的 native target 替代交付目标。
在 arm64/macOS 上可以生成 x86-64 Linux 汇编与 ELF；实际运行这些 ELF 需要配套 Linux 环境。

## 测量定义

三个真实源码内核：range_sum、branch_chain、call_chain。
分别测量未优化和固定中端 Pass 配置的完整链路：
`mem2reg, instcombine, simplifycfg, sccp, gvn, dce, verify`。
后端机器码优化固定为 0，避免把两种优化来源混在一起。

每个配置预热 2 次、采样 7 次，报告逐次样本及中位数：

- 源码到 IR：包含真实前端、中端、验证、序列化。
- 已校验交付到汇编：包含清单配对检查与实际 LLVM 18 后端。
- 端到端：从启动源码编译到 `.s` 成功写出，包含进程启动与文件 I/O。

这是完整 CLI 延迟；Python 桥接启动和校验成本包含在总耗时内，不能冒充纯编译器内部算法耗时。
[分阶段基准](README.md) 继续用于定位组件成本，其宿主 Clang 兼容结果单独保留。

## 正确性与产物

每个内核和配置保留 `.nova`、`.ll`、清单、`.s`、组装后的 x86-64 ELF、反汇编及原始报告。
每次生成的汇编须确定一致；使用 LLVM 18 校验 IR、将实际 `.s` 组装为 ELF，核对导出符号，
并对比“汇编后组装”与同一后端直接生成对象的指令流。

独立宿主副本另外执行全部整数输入 0..96，与 C++ 参考公式核对；优化前后 checksum 必须一致。
该行为检查明确不计入源码到汇编的计时，也不声称在 macOS 上运行了 Linux ELF。
宿主行为测试使用测试 Runtime，不能作为生产 GC、调度器和标准库性能验收。
本 benchmark 的完整端点是汇编生成；生产程序链接和目标机器执行另行验收。

本机实际 LLVM 18 后端结果见 [端到端实测](end-to-end-results.md)。
