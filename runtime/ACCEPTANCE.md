# Nova Runtime v1 · 验收矩阵

范围：`nova_runtime` 库本身。**不包含** `uni`/`math` 标准库、`nvld`/`nvp`、前端/中端、AArch64。
目标 profile：`x86_64-unknown-linux-gnu`。

## 1. 能力矩阵

| 能力 | 状态 | 验收方式 |
|---|---|---|
| Runtime ABI v1 符号 | ✅ | `ABI.h` static_assert；`runtime.core` 链接 |
| `String` / `Argument` / `Array` / `Task` 布局 | ✅ | `ABI.h` static_assert；单元测试 |
| `{}` 格式化、`{{`/`}}`、所有标量类型 | ✅ | `runtime.core`：all-types / escape / NUL / long string |
| float 格式化（默认 fixed6，可切换 shortest） | ✅ | `1.500000`、`-2.500000`；`NOVA_FLOAT_FORMAT=shortest` |
| 格式错误 trap（参数不足/过多/非法） | ✅ | fork 子进程验证 exit 134、`NOVA-R-FORMAT` |
| `input` bool/char/int/float/string | ✅ | `runtime.core`：跨行、`+123`、quoted `"hello world"` |
| `input` EOF/非法输入 trap | ✅ | fork 子进程验证 exit 134、`NOVA-R-INPUT` |
| `input` 不写坏目标 | ✅ | 解析成功后才写入；行缓冲跨输入调用 |
| `__nova_exit` 低 8 位 | ✅ | fork 子进程验证 300 → 44 |
| 非移动 mark-sweep GC | ✅ | `runtime.core`：basic / pointer map / task frame / borrow / reclaim |
| `roots_enter`/`root_slot`/`roots_leave` | ✅ | kind 1/2/3 根；嵌套 token；非法 kind trap |
| GC 统计 | ✅ | `nova_runtime_heap_bytes` / live / freed / collection_count / pause_us；bulk 1000 对象回收 |
| GC stride/repeat 与嵌套根 | ✅ | `runtime.core`：stride roots / nested roots |
| 任务、`await`、scope | ✅ | `runtime.core`：simple / await / structured scope |
| 任务结果槽作为 GC 根 | ✅ | `runtime.core`：task result slot；支持 `task_set_result_kind` 精确扫描 |
| BorrowCell string view 精确扫描 | ✅ | `runtime.core`：view data 保留、length 假指针不保留 |
| 流 `yield`/发布/消费 | ✅ | `runtime.core`：stream result |
| 借用 cell / region / 悬垂 trap | ✅ | `runtime.core`：borrow GC + dangling trap |
| trap / exit | ✅ | exit 134；`__nova_exit` 低 8 位（代码路径） |
| ASan/UBSan | ✅ | `runtime/build-asan`，`runtime.core` 通过；GC 压力下也通过 |
| stop-the-world 说明 | ✅ | 单线程/无 write barrier，stop-the-world 是当前 ABI 下的正确选择；pause 可观测 |

## 2. 全项目验收

| 项目 | 命令 | 结果 |
|---|---|---|
| 顶层测试 | `ctest --preset clang-debug` | 18/18 |
| Runtime 测试 | `ctest --test-dir runtime/build` | 1/1；`NOVA_GC_THRESHOLD=1` 也通过 |
| Runtime ASan/UBSan | `ctest --test-dir runtime/build-asan` | 1/1；GC 压力下通过 |
| 后端 CTest | `ctest --test-dir build/backend` | 5/5 |
| 后端黑盒 | `python3 backend/tests/test_backend.py build/backend/nova-llvm-backend` | 20/20 |
| 11 个示例 + GC 压力 | `./verify.sh` | 11/11 |
| 11 个示例走后端 + runtime + GC | 见 `examples/README.md` | 11/11 |

`verify.sh` 对每个程序设置 `NOVA_GC_THRESHOLD=1`，即每次 `allocate` 前都可能触发收集。

## 3. 明确未完成

- `uni` / `math` 标准库函数（`sqrt`、`pow`、`input_int`、`input_float`、字符串函数等）。
- 原生包 `.novai` / `_NV` 标准库符号对接。
- `nvld` / `nvp`。
- AArch64 / 其他 profile。
- 诊断语言包接入（runtime 只发 `NOVA-R-*` 码；语言包属于诊断模块）。
- 分代/并发/增量 GC；生产级长稳压测。
- 输入行编辑/回显、带空格字符串的输入语法。
- 浮点格式规范未定；runtime 默认 fixed6，可切换 shortest；不是唯一正确实现。

## 4. 关键命令

```sh
cd nvc
cmake --preset clang-debug
cmake --build --preset clang-debug --parallel
ctest --preset clang-debug

cmake -S runtime -B runtime/build -DCMAKE_BUILD_TYPE=Debug
cmake --build runtime/build --parallel
ctest --test-dir runtime/build --output-on-failure

cmake -S runtime -B runtime/build-asan -DCMAKE_BUILD_TYPE=Debug \
  -DNOVA_RUNTIME_SANITIZE=ON -DCMAKE_CXX_COMPILER=clang++
cmake --build runtime/build-asan --parallel
ASAN_OPTIONS=detect_leaks=1:halt_on_error=1 \
UBSAN_OPTIONS=halt_on_error=1 \
ctest --test-dir runtime/build-asan --output-on-failure

cd ..
./verify.sh
```
