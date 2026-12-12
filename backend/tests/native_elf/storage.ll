; Two independent ABI paths: load via a relocated descriptor and pass the
; resulting pointer to an external function. The linker resolves both.
target triple = "x86_64-unknown-linux-gnu"

@head = internal global i8 0, align 1
@arena = global [33554432 x i8] zeroinitializer, align 4096
@slot = global ptr null, align 64
@rozero = constant i64 0
@bytes = constant [5 x i8] c"A\00BCD"
@descriptor = constant {ptr, i64} {ptr getelementptr (i8, ptr @arena, i64 32), i64 13}, align 16
@relative = global ptr getelementptr (i8, ptr @arena, i64 -1)
@minus = global double -0.000000e+00
@external_value = external global i32
@imported = constant ptr @external_value
declare i32 @inspect(ptr)
define i32 @exercise(i1 %take) {
entry:
  br i1 %take, label %visit, label %zero
visit:
  %p = load ptr, ptr @descriptor
  %v = call i32 @inspect(ptr %p)
  ret i32 %v
zero:
  %h = load i8, ptr @head
  %h32 = zext i8 %h to i32
  ret i32 %h32
}
define ptr @read_global() align 64 {
  ret ptr @arena
}
