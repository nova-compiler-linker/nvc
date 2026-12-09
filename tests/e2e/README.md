# Nova 端到端生成测试（NVC → LLVM 18 → NVLD）

本目录生成带 `main` 的 Nova 程序，经真实 `nvc --emit=exe` 调用 LLVM 18 后端、`nvld-object-bind`、`nvld-compiler-link` 和自研 NVLD 生成静态 ELF，然后实际执行并核对退出码/输出。它不是只生成 IR 的编译测试。

## 前置

- NVC 的 `build/clang-release/nvc`
- `build/backend-llvm18/nova-llvm-backend`
- NVLD 的 `build/clang-release-local/`（`nvld-object-bind`、`nvld-compiler-link`）
- 显式 GNU SDK 和 Runtime 接口。可由 `make_sdk.py` 从真实 sysroot、`libnova_runtime.a` 和 NVLD 的 `runtime-interface.py` 生成；不下载依赖，不搜索宿主工具链。

```sh
python3 tests/e2e/make_sdk.py \
  --nvc-root /home/yys/nvc \
  --nvld-bin /home/yys/nvld/build/clang-release-local \
  --sysroot / --gcc-version 15 \
  --cxx /home/yys/.hermes/cache/scratch/clang-wsl \
  --nm /usr/lib/llvm-18/bin/llvm-nm \
  --output-dir build/nvld-e2e
```

本机使用 Ubuntu 26.04 的 `/usr` 作为完整 sysroot；SDK 的 `minimum-libc` 仍是 2.36，实际归档是 2.43。换固定 Debian sysroot 时应把 NVC Runtime 归档放进同一 sysroot，保持显式路径和摘要。

## 运行

```sh
python3 tests/e2e/generate_e2e.py --output build/e2e-corpus
python3 tests/e2e/run_e2e.py \
  --corpus build/e2e-corpus \
  --nvc build/clang-release/nvc \
  --backend build/backend-llvm18/nova-llvm-backend \
  --nvld-bin /home/yys/nvld/build/clang-release-local \
  --sdk build/nvld-e2e/sdk.json \
  --runtime-interface build/nvld-e2e/runtime-interface.json \
  --jobs 6
```

`--scale 3` 生成 408 例；`--optimize-every 3` 让每三个用例再走一遍优化 Pass 管线并重新链接执行。报告在 `build/e2e-report/summary.md`。

## 覆盖

算术与常量、range/while 循环、数组与数组形参、递归/调用链、字符串/切片/长度、类/构造/继承/override、引用参数、async/await、生成器/流迭代、`match`、多模块、`input`、`println` 格式化、整数溢出 trap。

每个用例都有独立的期望退出码和 stdout；trap 用例期望退出 134 且 stderr 含 `NOVA-R-`。默认 136 例（15 个方向），扩展到 408 例。

## 最近结果（2026-12-09）

- 136 例：0 失败，6 并发 7.1 s；46 个额外优化编译。
- 408 例（`--scale 3`）：0 失败，21.5 s；138 个额外优化编译。
- 官方 `nvld/tools/check-nvc-toolchain.py` 真实联调也通过：modules/math/async/input/trap 各 plain + optimized 共 10 个 ELF 实际执行，检查了 Runtime 输出、trap、N2/N3 缓存命中和 ABI 冲突保留旧产物。
- 端到端过程中发现并修复：async range 生成器把每个元素重复产出两次。原因是 range 循环的 SSA `phi` 在 async 帧 spill/resume 后回边收到的是旧游标；现在 async range 强制使用 frame 槽中的游标，同步 range 继续用 SSA phi。回归在 `tests/lowering/lowering_test.cpp`（async range 不得出现 `phi i64`）和本目录的 generators 用例。

## 边界

测试使用真实 NVC Runtime 归档和当前 GNU sysroot，生成静态 ELF 并在本机 Linux x86-64 执行；不覆盖生产 GC/调度器之外的性能，也不代表所有 Nova 特性的端到端支持。async/类/引用只使用当前前端和 Runtime 已接受的子集。`make_sdk.py` 是测试辅助，不属于生产链接器。
