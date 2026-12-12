; Allocate 100,000 distinct two-node cycles of 384-byte objects.
; Output on Linux: managed heap bytes before final GC, managed heap bytes
; after final GC, and collection count including the final explicit collection.
@edges = private constant [1 x i64] [i64 0]
@fmt = private constant [15 x i8] c"%lu %lu %lu\0A\00\00\00"
declare ptr @__nova_rt_v1_roots_enter()
declare void @__nova_rt_v1_root_slot(ptr, ptr, i32)
declare void @__nova_rt_v1_roots_leave(ptr)
declare ptr @__nova_rt_v1_allocate(i64, i32, ptr, i32, i64, i64)
declare void @nova_runtime_collect()
declare i64 @nova_runtime_heap_bytes()
declare i64 @nova_runtime_collection_count()
declare i32 @emit_stats(ptr, i64, i64, i64)

define i32 @main() {
entry:
  %ra = alloca ptr, align 8
  %rb = alloca ptr, align 8
  store ptr null, ptr %ra
  store ptr null, ptr %rb
  %roots = call ptr @__nova_rt_v1_roots_enter()
  call void @__nova_rt_v1_root_slot(ptr %roots, ptr %ra, i32 1)
  call void @__nova_rt_v1_root_slot(ptr %roots, ptr %rb, i32 1)
  br label %loop
loop:
  %i = phi i32 [0, %entry], [%next, %loop]
  %a = call ptr @__nova_rt_v1_allocate(i64 384, i32 8, ptr @edges, i32 1, i64 0, i64 1)
  store ptr %a, ptr %ra
  %b = call ptr @__nova_rt_v1_allocate(i64 384, i32 8, ptr @edges, i32 1, i64 0, i64 1)
  store ptr %b, ptr %rb
  store ptr %b, ptr %a
  store ptr %a, ptr %b
  store ptr null, ptr %ra
  store ptr null, ptr %rb
  %next = add i32 %i, 1
  %done = icmp eq i32 %next, 100000
  br i1 %done, label %finish, label %loop
finish:
  call void @__nova_rt_v1_roots_leave(ptr %roots)
  %before = call i64 @nova_runtime_heap_bytes()
  call void @nova_runtime_collect()
  %after = call i64 @nova_runtime_heap_bytes()
  %count = call i64 @nova_runtime_collection_count()
  %unused = call i32 @emit_stats(ptr @fmt, i64 %before, i64 %after, i64 %count)
  %empty = icmp eq i64 %after, 0
  %code = select i1 %empty, i32 0, i32 1
  ret i32 %code
}
