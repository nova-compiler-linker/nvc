; Backend-only fixture exercising the existing nova-runtime-v1 ABI.
@fields = private constant [1 x i64] [i64 0]
@file = private constant [10 x i8] c"native_gc!"

declare ptr @__nova_rt_v1_roots_enter()
declare void @__nova_rt_v1_root_slot(ptr, ptr, i32)
declare void @__nova_rt_v1_roots_leave(ptr)
declare ptr @__nova_rt_v1_allocate(i64, i32, ptr, i32, i64, i64)
declare ptr @__nova_rt_v1_region_enter(ptr)
declare void @__nova_rt_v1_region_leave(ptr)
declare ptr @__nova_rt_v1_borrow_create(ptr, ptr, i32, ptr, i32, i32, i32, ptr)
declare ptr @__nova_rt_v1_borrow_address(ptr, { ptr, i64 }, i32, i32, i32, i32)
declare void @nova_runtime_collect()
declare i1 @nova_runtime_is_live(ptr)

define i32 @main(i32 %argc, ptr %argv) {
entry:
  %first = alloca ptr, align 8
  %second = alloca ptr, align 8
  %borrowed = alloca i32, align 4
  %cycle = icmp eq i32 %argc, 1
  br i1 %cycle, label %gc, label %borrow
gc:
  store ptr null, ptr %first
  store ptr null, ptr %second
  %roots = call ptr @__nova_rt_v1_roots_enter()
  call void @__nova_rt_v1_root_slot(ptr %roots, ptr %first, i32 1)
  call void @__nova_rt_v1_root_slot(ptr %roots, ptr %second, i32 1)
  %a = call ptr @__nova_rt_v1_allocate(i64 8, i32 8, ptr @fields, i32 1, i64 0, i64 1)
  store ptr %a, ptr %first
  %b = call ptr @__nova_rt_v1_allocate(i64 8, i32 8, ptr @fields, i32 1, i64 0, i64 1)
  store ptr %b, ptr %second
  store ptr %b, ptr %a
  store ptr %a, ptr %b
  store ptr null, ptr %second
  call void @nova_runtime_collect()
  %a_alive = call i1 @nova_runtime_is_live(ptr %a)
  %b_alive = call i1 @nova_runtime_is_live(ptr %b)
  call void @__nova_rt_v1_roots_leave(ptr %roots)
  call void @nova_runtime_collect()
  %a_kept = call i1 @nova_runtime_is_live(ptr %a)
  %b_kept = call i1 @nova_runtime_is_live(ptr %b)
  %reachable = and i1 %a_alive, %b_alive
  %unreachable_kept = or i1 %a_kept, %b_kept
  %reclaimed = xor i1 %unreachable_kept, true
  %ok = and i1 %reachable, %reclaimed
  %code = select i1 %ok, i32 0, i32 12
  ret i32 %code
borrow:
  store i32 17, ptr %borrowed
  %region = call ptr @__nova_rt_v1_region_enter(ptr null)
  %cell = call ptr @__nova_rt_v1_borrow_create(ptr %borrowed, ptr null, i32 0, ptr %region, i32 0, i32 0, i32 0, ptr null)
  call void @__nova_rt_v1_region_leave(ptr %region)
  %result = call ptr @__nova_rt_v1_borrow_address(ptr %cell, { ptr, i64 } { ptr @file, i64 10 }, i32 1, i32 1, i32 1, i32 2)
  ret i32 13
}
