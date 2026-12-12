; Cross-call root-slot test for the non-moving nova-runtime-v1 GC.
; Only the root SLOT ADDRESSES escape. Keeping the same object pointers alive
; as SSA values (in registers/spill slots) must not implicitly pin them.
target triple = "x86_64-unknown-linux-gnu"

%String = type { ptr, i64 }
%Array = type { ptr, ptr }
@pointer_offsets = private constant [1 x i64] [i64 0], align 8

declare ptr @__nova_rt_v1_roots_enter()
declare void @__nova_rt_v1_root_slot(ptr, ptr, i32)
declare void @__nova_rt_v1_roots_leave(ptr)
declare ptr @__nova_rt_v1_allocate(i64, i32, ptr, i32, i64, i64)
declare void @nova_runtime_collect()
declare i64 @nova_runtime_live_allocations()
declare i64 @nova_runtime_collection_count()
declare zeroext i1 @nova_runtime_is_live(ptr)

define internal i1 @check_nested(ptr %owner) {
  %slot = alloca %Array, align 8
  store %Array zeroinitializer, ptr %slot, align 8
  %token = call ptr @__nova_rt_v1_roots_enter()
  call void @__nova_rt_v1_root_slot(ptr %token, ptr %slot, i32 3)

  ; First publish the shape, then the data pointer. At threshold 1 the
  ; allocation between these stores must see the partial root update.
  %shape = call ptr @__nova_rt_v1_allocate(i64 24, i32 8, ptr null, i32 0, i64 0, i64 1)
  %total = getelementptr i64, ptr %shape, i64 1
  %dim = getelementptr i64, ptr %shape, i64 2
  store i64 1, ptr %shape
  store i64 2, ptr %total
  store i64 2, ptr %dim
  %s = insertvalue %Array zeroinitializer, ptr %shape, 1
  store %Array %s, ptr %slot, align 8
  %data = call ptr @__nova_rt_v1_allocate(i64 16, i32 8, ptr @pointer_offsets, i32 1, i64 8, i64 2)
  %a = insertvalue %Array %s, ptr %data, 0
  store %Array %a, ptr %slot, align 8
  %kid = call ptr @__nova_rt_v1_allocate(i64 8, i32 8, ptr null, i32 0, i64 0, i64 1)
  %data_valid = call zeroext i1 @nova_runtime_is_live(ptr %data)
  br i1 %data_valid, label %publish, label %lost_root
lost_root:
  call void @__nova_rt_v1_roots_leave(ptr %token)
  ret i1 false
publish:
  %last = getelementptr ptr, ptr %data, i64 1
  store ptr %kid, ptr %last, align 8

  ; The second array element is the *only* root path to kid.
  %unused = call ptr @__nova_rt_v1_allocate(i64 8, i32 8, ptr null, i32 0, i64 0, i64 1)
  %count = call i64 @nova_runtime_collection_count()
  %automatic = icmp uge i64 %count, 4
  call void @nova_runtime_collect()
  %n = call i64 @nova_runtime_live_allocations()
  %four = icmp eq i64 %n, 4
  %owner_ok = call zeroext i1 @nova_runtime_is_live(ptr %owner)
  %shape_ok = call zeroext i1 @nova_runtime_is_live(ptr %shape)
  %data_ok = call zeroext i1 @nova_runtime_is_live(ptr %data)
  %kid_ok = call zeroext i1 @nova_runtime_is_live(ptr %kid)
  %unused_alive = call zeroext i1 @nova_runtime_is_live(ptr %unused)
  %unused_dead = xor i1 %unused_alive, true
  %a1 = and i1 %owner_ok, %shape_ok
  %a2 = and i1 %data_ok, %kid_ok
  %a3 = and i1 %unused_dead, %four
  %a4 = and i1 %a1, %a2
  %a5 = and i1 %a3, %a4
  %all = and i1 %a5, %automatic
  call void @__nova_rt_v1_roots_leave(ptr %token)
  call void @nova_runtime_collect()
  %remaining = call i64 @nova_runtime_live_allocations()
  %one = icmp eq i64 %remaining, 1
  %owner_still = call zeroext i1 @nova_runtime_is_live(ptr %owner)
  %after = and i1 %one, %owner_still
  %ok = and i1 %all, %after
  ret i1 %ok
}

define i32 @main() {
  %slot = alloca %String, align 8
  store %String zeroinitializer, ptr %slot, align 8
  %outer = call ptr @__nova_rt_v1_roots_enter()
  call void @__nova_rt_v1_root_slot(ptr %outer, ptr %slot, i32 2)
  %owner = call ptr @__nova_rt_v1_allocate(i64 32, i32 8, ptr null, i32 0, i64 0, i64 1)
  %view = getelementptr i8, ptr %owner, i64 7
  %s = insertvalue %String {ptr null, i64 2}, ptr %view, 0
  store %String %s, ptr %slot, align 8
  %inner_ok = call i1 @check_nested(ptr %owner)
  ; Clear the root in place, while its address is still registered.
  store %String zeroinitializer, ptr %slot, align 8
  call void @nova_runtime_collect()
  %left = call i64 @nova_runtime_live_allocations()
  %empty = icmp eq i64 %left, 0
  call void @__nova_rt_v1_roots_leave(ptr %outer)
  %ok = and i1 %empty, %inner_ok
  %rc = select i1 %ok, i32 0, i32 27
  ret i32 %rc
}
