# 固定 GNU profile 的 math 对象包

`include/nova/Std/Math.def` 同时驱动前端语义声明、C++ 包装函数／常量和对象记录生产者，避免签名分叉。包含 int／float `abs`、float `fabs`、`sin`、`cos`、`sqrt`、`floor`、`ceil`、`pow` 与只读 binary64 `PI`／`E`。三角函数使用弧度；浮点直接调用目标 GNU C++ 数学库，不开启 fast-math。int `abs(INT_MIN)` 调用真实 Runtime 的 2002 算术 trap，避免 C++ 有符号溢出。

构建必须显式给出固定 GNU sysroot、工具版本目录和与当前共享 C 声明对应的 Runtime 接口：

```sh
python3 tools/build-math.py --cxx /tools/clang++ \
  --sysroot /sdk/sysroot --gcc-version 12 \
  --nvld-object-bind /tools/nvld-object-bind \
  --runtime-interface /sdk/runtime-interface.json \
  --work-dir /build/new-math-dir --output /build/math.bound.o \
  --package-origin local:math --package-version 1.0.0
```

工作目录必须是新目录。工具编译真实 `Math.cpp`，按同一表给出明确的语言实体及 SysV 标量签名；Runtime trap 的 C 声明由共享头检查，绑定阶段再次验证归档和接口。NVLD 计算严格记录的摘要，并检查 ELF 提供者。调用方使用 `nvc --emit=exe ... --link-package /build/math.bound.o`。

这不是包下载或版本解算工具。包 origin/version 是调用方身份，不决定后续发行策略。构建只针对当前 Linux x86-64 GNU ELF 目标；三宿主发行和 Windows 进程／GNU 工具链适配仍在后续工作中。

`compiler.math-wrappers` 在宿主直接检查同一包装层的标量结果、NaN／Inf／负零和整数溢出路径，trap 使用明确测试替身。真实 Runtime／GNU SDK 的跨目标联合链接另外记录；宿主测试不等于 Linux 目标执行。
