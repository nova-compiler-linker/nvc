# Nova Runtime v1

`nova_runtime` 是 `nova-runtime-v1` ABI 的 production-side 实现，替代
`tests/lowering/RuntimeFixture.cpp` 这个测试替身。它不依赖 LLVM、前端或中端。

ABI 头文件：[`include/nvc/runtime/ABI.h`](../include/nvc/runtime/ABI.h)
接口规范：[`docs/middle-end/runtime-abi-v1.md`](../docs/middle-end/runtime-abi-v1.md)

## 已实现

| 部分 | 实现 |
|---|---|
| 内存 | 非移动、零填充的 `allocate`；按 pointer map（offsets/stride/repeat）扫描字段 |
| GC | 非移动 mark-sweep；根 = `roots_enter`/`root_slot`/`roots_leave` 注册的槽、任务帧、BorrowCell |
| 格式化 | `{}` 占位、`{{`/`}}` 转义、bool/char/int/float/string 渲染；格式错误 trap |
| I/O | `print`/`println` 写入 stdout；`input` 解析 bool/char/int/float/string，失败 trap |
| 借用 | `BorrowCell`、region 代际、`borrow_address` 的悬垂引用 trap |
| 任务 | 协作式单线程调度、`await` 轮询、结构化并发 `scope_*` |
| 流 | `yield` 元素的发布/消费/放弃、生成器 |
| 终止 | `__nova_trap` 刷新输出后 `_Exit(134)`；`__nova_exit` 取低 8 位 |
| 统计/测试 | heap bytes、live allocations、collection count、last freed bytes、force collect、reset |

## 格式化与输入语义

### format / print / println

- 格式串是第一个 `Argument`（kind=5，`{ptr,len}`，可含 NUL）。
- `{}` 按顺序消费后面的参数；`{{` / `}}` 输出字面 `{` / `}`。
- 支持 bool（true/false）、char（单字节）、int（十进制）、float（默认固定 6 位小数；`NOVA_FLOAT_FORMAT=shortest` 切换为 shortest round-trip）、string（原始字节）。
- 参数不足/过多、非法 kind、未匹配括号 → `__nova_trap(2006)`，消息带 `NOVA-R-FORMAT`。
- `print` 不换行、不强制 flush；`println` 追加 `\n` 并 flush。

### input

- 一次读一个空白分隔的 token；EOF/非法输入 trap `NOVA-R-INPUT`（2007）。
- bool：`true`/`false`/`1`/`0`。
- char：恰好一个字节。
- int：十进制，支持前导 `+`/`-`，范围按 `int32`。
- float：`strtod` 语法（含 `nan`/`inf`），必须完整消费 token。
- string：token 原始字节；分配在新的 runtime 堆对象里，写回 `String{data,len}`。
- 只有解析成功后才写目标；失败不留下半写状态。
- 支持带空格的 quoted string（例如 `"hello world"`）；不实现行编辑/回显。输入按行缓冲、按 token 消费，不是终端 UI。

## 构建与测试

顶层构建会自动构建 `nova_runtime` 和 `nova-runtime-tests`：

```sh
cd nvc
cmake --preset clang-debug
cmake --build --preset clang-debug --parallel
ctest --preset clang-debug -R runtime
```

只构建 runtime：

```sh
cmake -S runtime -B runtime/build -DCMAKE_BUILD_TYPE=Debug
cmake --build runtime/build --parallel
ctest --test-dir runtime/build --output-on-failure
NOVA_GC_THRESHOLD=1 ctest --test-dir runtime/build --output-on-failure
```

ASan/UBSan：

```sh
cmake -S runtime -B runtime/build-asan -DCMAKE_BUILD_TYPE=Debug \
  -DNOVA_RUNTIME_SANITIZE=ON -DCMAKE_CXX_COMPILER=clang++
cmake --build runtime/build-asan --parallel
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
UBSAN_OPTIONS=halt_on_error=1 \
ctest --test-dir runtime/build-asan --output-on-failure
```

## 使用

```sh
clang-18 -c program.ll -o program.o
clang++-18 -no-pie program.o build/clang-debug/runtime/libnova_runtime.a -o program
./program
```

如果后端对象用 `--reloc-model pic` 生成，可以去掉 `-no-pie`，链接进默认 PIE 可执行文件。

## GC 行为

- 默认阈值 4 MiB；可用环境变量 `NOVA_GC_THRESHOLD` 覆盖（单位字节）。
- 设为 `1` 会让每次 `allocate` 前都尝试收集，用于压力测试。
- 根包括：
  - `roots_enter` 返回的 token 中通过 `root_slot` 登记的槽；
  - 每个 `Task` 的 frame（按 `gc_offsets`）和 result slot（优先精确 kind，回退 shape/range 扫描）；
  - 所有 `BorrowCell` 的 copy/owner/address/parent。
- 收集是非移动的，所以已返回给 Nova 的地址在对象存活期间不变。
- 结果槽：中端可调用 `task_set_result_kind` 提供精确类型（0 值、1 类、2 string、3 array），Runtime 只扫描真实指针字；未调用时按 `result_size` 做形状/范围扫描（可能多保留）。
- `BorrowCell::copy`：string view 描述符（copy_flags=1、copy_bytes=16、origin=View）只扫描 data 字，不把 length 当指针；其他 copy 仍按 8 字节范围扫描。
- 这两种回退都是“可能多保留、不会少保留”。
- 当前是 stop-the-world、单线程；没有分代/并发/增量收集。原因是 ABI 没有写屏障，单线程协作式运行时也没有并发 mutator；在这个前提下，stop-the-world 是能保证不漏根的方案。若要做并发/增量 GC，需要编译器插入 write barrier 或运行时在安全点暂停所有任务，属于 ABI/编译器级改动。
- `nova_runtime_last_gc_pause_us()` / `nova_runtime_total_gc_pause_us()` 提供暂停统计，便于压力测试。
- 这是首版实现，不是经过长时间压力验证的生产 GC；大规模程序仍应配合
  `NOVA_GC_THRESHOLD` 做压力测试。
- `nova_runtime_heap_bytes()` 返回当前登记的字节数；`nova_runtime_last_collection_freed_bytes()`
  和 `nova_runtime_collection_count()` 用于验证 sweep 确实回收。
- 测试 API 不是 Nova ABI，只供 `runtime.core` 使用。

## 运行时错误码

| 场景 | 码 | 行为 |
|---|---|---|
| 格式串/参数不匹配、非法 `{}` | `NOVA-R-FORMAT`（2006） | trap，exit 134 |
| `input` 解析失败/EOF | `NOVA-R-INPUT`（2007） | trap，exit 134 |
| 悬垂引用 | `NOVA-R-DANGLING-REFERENCE`（2005） | trap，exit 134 |
| 调度器死锁/步数超限 | 运行时诊断 | exit 134 |

格式/输入错误没有源码位置（ABI 的 `format`/`input` 不带位置）；中端 trap 仍带文件/行。

## 限制

- 单线程协作式调度；不提供真并行。
- 没有生产标准库（`uni`/`math` 的完整接口）、没有 `nvld`/`nvp`。
- 目标 profile 固定为 x86-64 Linux；没有 AArch64 实现。
- `input` 按空白分隔 token 读取；不实现行缓冲/回显/终端编辑。
- 浮点格式规范未定；runtime 默认固定 6 位小数（`%.6f`），可用 `NOVA_FLOAT_FORMAT=shortest` 切换为最短往返形式。这是实现定义行为，不是 Nova 语言规范强制。
- 未提供精确 kind/copy 元数据时，回退扫描可能延长对象寿命；string view 已精确处理；没有析构/finalizer。
- 测试 API `nova_runtime_collect` / `nova_runtime_is_live` /
  `nova_runtime_live_allocations` / `nova_runtime_heap_bytes` /
  `nova_runtime_last_collection_freed_bytes` / `nova_runtime_collection_count` /
  `nova_runtime_last_gc_pause_us` / `nova_runtime_total_gc_pause_us` /
  `nova_runtime_set_gc_threshold` / `nova_runtime_reset` 不属于 Nova ABI，只供 runtime 测试使用。
- 完整验收矩阵见 [`ACCEPTANCE.md`](ACCEPTANCE.md)。

## 与测试替身的关系

`tests/lowering/RuntimeFixture.cpp` 仍然保留：它只证明中端生成的调用顺序/布局，不实现
GC、格式化、输入解析或生产调度。新代码和示例应链接 `nova_runtime`。
