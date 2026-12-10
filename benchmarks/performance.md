# NVC 最新性能数据（自动导出）

本目录保存最后一轮优化后的原始 `results.json`，图表在 `benchmarks/figures/`。

## 本轮优化

- 在 lowering 中记录常量 `range(start, stop, step)` 的循环变量值域；该值域只用于**证明固定维数组下标安全**，不改变循环或整数语义。
- 当固定维数组的下标是常量、或循环变量且完整值域落在 `[0, dimension)` 时，省略该维的 `NOVA-R-BOUNDS` 检查；动态数组、无法证明的循环和负数下标保留检查。
- 这是对任意固定维数组和任意常量范围循环生效的通用规则，没有针对 benchmark 内核的特判。

## 1. 标量运行期

| 内核 | NVC ns/次 | Clang -O2 ns/次 | GCC -O2 ns/次 | NVC/Clang |
|---|---:|---:|---:|---:|
| range_sum | 24.18 | 1.58 | 7.60 | 15.35x |
| branch_chain | 6.77 | 2.99 | 4.37 | 2.26x |
| call_chain | 28.69 | 27.08 | 28.31 | 1.06x |

## 2. 同步特性运行期

| 内核 | NVC ns/次 | Clang -O2 ns/次 | GCC -O2 ns/次 | NVC/Clang |
|---|---:|---:|---:|---:|
| arrays | 72.01 | 39.34 | 23.44 | 1.83x |
| strings | 110.90 | 64.80 | 66.61 | 1.71x |
| classes | 137.03 | 1.60 | 1.60 | 85.83x |
| references | 72.62 | 1.58 | 1.59 | 46.08x |
| match | 71.35 | 42.26 | 97.35 | 1.69x |

### 公平调用边界（C++ noinline）

| 内核 | NVC ns/次 | Clang -O2 opaque ns/次 | NVC/Clang |
|---|---:|---:|---:|
| classes | 136.27 | 141.09 | 0.97x |
| references | 70.55 | 65.98 | 1.07x |

## 3. 18 内核矩阵

| 内核 | NVC ns/次 | Clang -O2 ns/次 | GCC -O2 ns/次 | NVC/Clang |
|---|---:|---:|---:|---:|
| arith_chain | 1.50 | 1.54 | 1.46 | 0.97x |
| nested_loop | 45.41 | 1.52 | 1.56 | 29.90x |
| countdown | 11.63 | 1.57 | 2.05 | 7.40x |
| array_write | 435.63 | 1.51 | 3.99 | 289.11x |
| array_sum | 7.09 | 1.53 | 1.52 | 4.63x |
| array_iter | 7.66 | 1.50 | 1.53 | 5.11x |
| strings | 115.80 | 67.19 | 60.86 | 1.72x |
| string_slice | 176.71 | 1.51 | 8.52 | 117.31x |
| class_fields | 137.41 | 124.84 | 120.44 | 1.10x |
| class_virtual | 46.39 | 1.55 | 1.53 | 29.93x |
| class_virtual_loop | 108.00 | 65.21 | 1.52 | 1.66x |
| references | 64.86 | 66.69 | 67.33 | 0.97x |
| reference_swap | 14.09 | 27.91 | 35.68 | 0.50x |
| match | 76.80 | 41.43 | 86.39 | 1.85x |
| branch_chain | 3.80 | 2.50 | 2.89 | 1.52x |
| recursion | 208.61 | 90.84 | 46.16 | 2.30x |
| gcd | 6.81 | 6.19 | 6.15 | 1.10x |
| call_chain | 8.73 | 6.79 | 6.75 | 1.29x |

## 4. 编译期（源码→目标文件，size=1024）

| 工作负载 | NVC ms | Clang -O2 ms | GCC -O2 ms | NVC/Clang |
|---|---:|---:|---:|---:|
| branch_chain | 571.9 | 283.0 | 952.5 | 2.02x |
| many_functions | 1294.3 | 680.7 | 436.8 | 1.90x |
| loops | 4390.1 | 2723.7 | 4250.9 | 1.61x |
| arrays | 71.2 | 24.9 | 16.0 | 2.86x |
| strings | 2837.0 | 22191.3 | 8969.4 | 0.13x |
| classes | 1751.8 | 222.0 | 199.3 | 7.89x |
| references | 751.1 | 111.4 | 69.7 | 6.74x |
| match | 109.5 | 63.0 | 19.8 | 1.74x |

源码→IR 阶段 `nvc_ir` 的耗时明显低于目标文件阶段；上表把 NVC 的完整 lowering + LLVM 后端 + 目标文件生成与 C++ 的解析/优化/目标文件生成对照，反映的是真实编译链路，不是 linker。

## 图表

![标量运行期](figures/runtime.svg)

![特性运行期](figures/feature-runtime.svg)

![18 内核矩阵](figures/runtime-suite.svg)

![编译期源码→目标文件](figures/object-compile.svg)

![源码→IR 规模](figures/source-ir-scale.svg)

## 验证

- `nvc-lowering-tests`: 22 groups 通过
- CTest: 23/23 通过
- e2e: 192 例 0 失败
- e2e 扩展: 576 例 0 失败
- 压测: 11,299 例 0 失败

> 原始数据在 `results/`；固定次数 C++ 对照可能被整段折叠，不能把原始倍数当作单条指令差距。