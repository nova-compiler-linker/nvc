# 中端—Runtime ABI v1

版本 `nova-runtime-v1`，默认符号前缀 `__nova_rt_v1_`。这是具体运行时接口设计，不是对语言规范的改写。语言规范为 `docs/spec/Nova语言规范-1.0.md`。完整 C++17 物理声明见 `include/nvc/runtime/ABI.h`；实际模块所需的符号/IR 签名见交付清单。所有调用采用所选 x86-64 Linux profile 的 C 调用约定，无异常穿越 Nova 帧。错误立即 trap；不得展开清理。

## 数据与调用

| 数据 | 布局/含义 |
|---|---|
| bool/char/int/float | i1/i8/i32/double；bool/char 按 zeroext 调用；char 0..255 |
| String | `{ptr data, i64 length}`，16B，长度为 UTF-8 字节数，可含 NUL；数据只读，不要求以 NUL 终止 |
| Array | `{ptr data, ptr shape}`，16B；shape 为 i64 rank、i64 total、随后 rank 个正 i64 dimension；元素 row-major |
| Class | 指向堆对象的 8B 句柄；offset0 为 vptr；基类字段后按类型对齐追加派生字段，最大对齐8 |
| vtable | offset0 为 String 类名，offset16 为 `String(*)(void*)` 字符串钩子或空，offset24 起每槽8B方法指针 |
| 内部 Ref | 指向 Runtime BorrowCell 的 8B 句柄；BorrowCell 内容由 Runtime 私有维护 |
| Task/Stream/Scope | Runtime opaque 指针；Task 和 Stream 使用同一任务物理协议，generator 标志区分 |
| 格式化参数 | 24B：i32 kind、i32 flags、16B payload；tag=1 bool/2 char/3 int/4 float/5 String；flags 当前0 |

内部 Nova 的 String/Array 按聚合值传递/返回；数组赋值复制句柄，不深拷贝。原生包边界按规范既有约定传描述符地址；聚合原生结果返回描述符地址，中端立即复制。原生 Ref 实参先调用 borrow_address，传经校验的 referent 裸地址；原生 Ref 返回的地址按调用点 BorrowFact 封装。原生导入的精确符号由共享映射提供。原生包需要负责其导出 wrapper，不能把内部 BorrowCell 当 C referent 地址。

原生字符串参数/返回需遵守16B布局、明确存活期、禁止宿主语言异常外抛。内部符号保留规范 UTF-8 字节长度编码；数组重载的 a 编码冲突不擅自改规范，必须提供一致的显式符号映射，否则拒绝。

## 分配与 GC

`allocate(size,alignment,offsets,offset_count,stride,repeat)` 返回零填充、非移动存储。offsets 是只读小端 u64 字节偏移表；每个 k∈[0,repeat) 扫描 base+offset+stride*k 的指针。指针可指对象内部，GC 必须能够关联原分配；静态地址/代码地址不作为托管对象释放。对象图包含 vptr；数组图包含元素中的字符串/对象指针，shape 可为静态存储。

同步函数用 roots_enter 得到令牌，root_slot 注册实际槽地址与 kind（1 指针/2 String/3 Array），roots_leave 一次解除该函数登记。动态槽中的 GC 字段在登记前初始化；这不赋予语言变量提前读取的权限。参数、临时结果、返回前计算的值会保守保活至函数退出，允许比最后使用更长，不允许更短。

roots_enter/root_slot/roots_leave、region 操作和发布/查询操作必须遵守“登记之前不收集未发布返回值”的约定；allocate 返回后，中端立即保存并登记，期间的登记不得触发遗漏该返回值的收集。GC 可在完成参数/临时值发布的分配与调度安全点运行。任务帧零填充，task_create 先拿到完整 pointer map，再执行任何 resume；Runtime 必须把任务帧与仍可观察的结果作为根。引用 cell 自身为托管对象，GC 扫描其强依赖、owned copy、父 cell；owner 存活检测需弱引用/代际机制，不能通过普通强根把短生命周期 owner 永久延长。

## BorrowCell 与区域

region_enter(parent) 创建本次动态词法区域；region_bind(region,slot) 把槽绑定到这一代区域；region_leave 使这一代失效，且须容忍空句柄/重复离开。循环每次进入块产生新区域，不得仅用栈地址判断代际存活。

borrow_create(address,owner,origin,region,copy_bytes,copy_flags,referent_kind,parent) 创建 cell。origin 与 AST 枚举顺序一致：0 LocalSlot、1 ParameterSlot、2 ParameterBorrow、3 StaticStorage、4 HeapInterior、5 View。若 owner 是已 region_bind 的槽，以绑定代际为准；参数转发要保留 parent 的来源链，不能错误绑定为被调函数局部槽。

copy_bytes=0 时 address 是 referent 地址；copy_flags=1、copy_bytes=16 时复制切片描述符，但不复制/拥有底层 buffer；copy_flags=2 是调用期间只读临时值的自有副本，按 referent_kind 扫描，其中的原值仍遵守其句柄所有权。父 cell 依赖关系不能丢失。HeapInterior 的 owner 是原堆分配，View 的 owner 是 buffer/上级借用来源。Runtime 必须识别原分配存活与代际，不能在释放后误把地址复用当作原 owner 存活。

borrow_address 在每次实际解引用前验证完整来源链、区域及弱 owner，失败发出 NOVA-R-DANGLING-REFERENCE。其参数包含 UTF-8 文件 String、起止行列；成功返回当前 referent 裸地址。字符串视图只读性和禁止逃逸局部引用由前端静态检查；动态校验负责运行期的实际失效。返回 Borrow 时中端要求明确 provenance，不接受丢失来源的引用结果。异步参数/借用结果与生成器借用元素直接持久化 cell，不能降格成地址或错误按元素标量读槽。

## 任务帧与调度

FrameHeader 前16B为 i32 state、i32 reserved、ptr task，结果槽从16开始；参数和持久值按8字节分配，实际偏移/指针表由中端生成，不由 Runtime 猜测。resume 物理签名 `void(ptr frame)`。每个跨恢复点可能使用的 SSA 值和局部存储均写入 frame；phi 的输入在各前驱重新加载，不依赖暂停前的机器栈。

1. task_create 接收 resume、frame_size、result_offset、result_size、generator、gc_offsets/gc_count，分配未启动任务和零填充帧，不执行源码。
2. 中端取 task_frame，写 task 字段和参数；调用方 scope_register 后才 task_start。普通任务可启动；流按消费需求启动。
3. task_poll(task,waiting_frame) 返回 true 表示结果完成；false 时登记等待关系。唤醒等待者时，所等待条件必须已经成立，因为恢复续点不会重新执行该次 poll。
4. task_result 仅对完成任务有效；完成结果可重复读取，重复 await 不重复执行任务。task_complete 发布结果并唤醒等待者。
5. 调度为单线程合作式；Runtime 不在普通同步调用中抢占执行其他 Nova 用户任务。start/唤醒可入队，恢复只能发生在明确切换点。
6. 可选精确结果元数据：中端在 `task_create` 后可调用 `task_set_result_kind(task, kind)`，kind=0 值/none、1 类句柄、2 string、3 array。Runtime 据此只扫描结果槽中真实的指针字；未调用时退回“按 result_size 的形状/范围扫描”，可能多保留但不会漏根。

scope_enter(ownerTask) 为本次动态词法块建任务归属。scope_register 只登记尚未启动的任务；Runtime 保活登记项。退出时中端先从内到外 scope_prepare_close，再 scope_close。prepare_close 启动尚未执行的普通子任务、放弃未耗尽生成器，不取消普通任务；重复调用安全。scope_close 成立才返回 true；否则登记等待帧，必须在该块所有任务完成后才唤醒。正常块尾、return、break、continue 均生成相应等待，return 表达式先求值保存，之后等待，不能让等待重算返回表达式。

## 流与放弃

stream_poll 等待“有元素或流结束”；stream_has_value 区分，stream_value 指向结果槽，stream_consume 消费单个元素。yield 写结果、写下一状态，stream_publish 后 resume 返回，不能继续执行用户语句。结果是 Borrow 时，结果槽保存 cell 指针；消费者遵守 AST 绑定模式。

break、赋值覆盖流、丢弃流和归属块退出触发 stream_abandon。false 表示尚需等待清理，恢复时条件须已成立。Runtime 设置 abandoned，清除待消费元素，并安排生成器恢复到中端生成的放弃分支；该分支只等待其子任务并结束流，不运行后续源码，也没有用户析构/通用 cleanup。暂停在 yield/await/内部等待的生成器均须能被唤醒到这一分支。stream_complete 完成并唤醒消费者/等待者，空句柄/重复完成清理需安全。

run_main 驱动异步入口直至其自身及结构化子任务完成，并取得 int 返回值。生产 Runtime 需另外明确资源耗尽/调度死锁的报告策略，不得把测试调度器的步数上限当语言规则。

## 字符串、I/O 与终止

format/write 接受中端已按源码顺序求值的带标签数组；参数只在本次同步调用期间有效。Runtime 按规范实现 `{}`、格式错误和输出缓冲；中端在遇类值时读取动态 vtable 钩子，或退回动态类名，再封装为 String。format 返回新 String；显式 InitializeOnNormalReturn 的可变输出由中端写回，普通借用字符串不是隐式输出目标。write 的 newline 标志区分 print/println。

input(kind,destination) 成功正常返回前完整初始化对应值，不得读未初始化的 destination。解析/失败输出行为按规范实现；普通库的成功条件写入接口仍由原生声明的参数效果表达，不能给所有函数偷偷添加 Initialize 语义。

trap 采用第五章保留符号桥接 `__nova_trap(i32,ptr file,i32 line,String message)`；message 包含规范 NOVA-R 码、完整起止行列及函数，不能只保留数值2001/2002/2005。Runtime 输出 trap 前刷新已发生输出、立即终止；本 profile 约定134，不运行块等待/析构。`__nova_exit(i32)` 立即按低8位退出，不允许返回或异常展开。自定义 trap/exit 符号由配置给出，签名不变。

这些协议由生产 Runtime 实现。本仓库 [`runtime/`](../../runtime/README.md) 提供首版 production-side 实现：非移动 mark-sweep GC、`{}` 格式化、`input` 解析、借用 cell 和协作式任务/流调度。`tests/lowering/RuntimeFixture.cpp` 仍是测试替身，只证明中端生成的调用顺序、布局和状态转移，不实现 GC、完整格式化/输入解析或生产调度策略。
