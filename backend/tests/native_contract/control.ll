; Repeated backedge parallel copies with a cycle, a switch, a critical edge
; into the loop latch, and two PHIs that refer to edge-local values.
define i64 @rotate(i64 %n, i64 %seed) {
entry:
  br label %loop
loop:
  %i = phi i64 [0, %entry], [%next, %latch]
  %a = phi i64 [%seed, %entry], [%b, %latch]
  %b = phi i64 [17, %entry], [%c, %latch]
  %c = phi i64 [41, %entry], [%a, %latch]
  %s = phi i64 [0, %entry], [%total, %latch]
  %finished = icmp eq i64 %n, %i
  br i1 %finished, label %exit, label %test
test:
  %tag = and i64 %i, 3
  switch i64 %tag, label %latch [i64 1, label %plus
                                 i64 2, label %minus
                                 i64 3, label %bits]
plus:
  %p = add i64 %a, %b
  br label %latch
minus:
  %m = sub i64 %b, %c
  br label %latch
bits:
  %x = xor i64 %a, %c
  br label %latch
latch:
  %value = phi i64 [%a, %test], [%p, %plus], [%m, %minus], [%x, %bits]
  %factor = phi i64 [2, %test], [3, %plus], [5, %minus], [7, %bits]
  %part = mul i64 %value, %factor
  %total = add i64 %s, %part
  %next = add i64 %i, 1
  br label %loop
exit:
  ret i64 %s
}

; Signed negative GEP index and non-overlapping vs. overlapping byte copies.
; Building the expected result does not rely on the host's pointer arithmetic.
declare void @llvm.memmove.p0.p0.i64(ptr, ptr, i64, i1 immarg)
define i64 @move_element(i64 %x, i64 %y) {
  %arr = alloca [3 x i64], align 8
  %third = getelementptr i64, ptr %arr, i64 2
  %second = getelementptr i64, ptr %third, i32 -1
  store i64 %x, ptr %arr, align 8
  store i64 %y, ptr %second, align 8
  call void @llvm.memmove.p0.p0.i64(ptr %second, ptr %arr, i64 16, i1 false)
  %a = load i64, ptr %second, align 8
  %b = load i64, ptr %third, align 8
  %diff = sub i64 %a, %b
  ret i64 %diff
}

; No fast-math flags: signed zero and quiet-NaN payloads must survive fneg.
define i64 @negate_bits(i64 %x, i64 %unused) {
  %a = bitcast i64 %x to double
  %b = fneg double %a
  %r = bitcast double %b to i64
  ret i64 %r
}

define i64 @to_double_bits(i64 %x, i64 %unused) {
  %a = uitofp i64 %x to double
  %r = bitcast double %a to i64
  ret i64 %r
}

define i64 @to_uint(i64 %x, i64 %unused) {
  %a = bitcast i64 %x to double
  %r = fptoui double %a to i64
  ret i64 %r
}

; The input stays live past the branch, so the cold edge cannot simply reuse
; its register. The sole use of %rare is in a cold successor with one incoming
; edge; delay a spill of that value until the edge is actually taken.
define i64 @cold_edge(i64 %n, i64 %offset) {
entry:
  %a = add i64 %n, 5
  %b = add i64 %n, 6
  %c = add i64 %n, 7
  %d = add i64 %n, 8
  %e = add i64 %n, 9
  %f = add i64 %n, 10
  %test = icmp ne i64 %n, 0
  %rare = add i64 %n, %offset
  br i1 %test, label %hot, label %cold, !prof !0
hot:
  %ab = add i64 %a, %b
  %abc = add i64 %ab, %c
  %abcd = add i64 %abc, %d
  %abcde = add i64 %abcd, %e
  %abcdef = add i64 %abcde, %f
  %partial = add i64 %abcdef, %n
  %result = add i64 %partial, %offset
  ret i64 %result
cold:
  ret i64 %rare
}

!0 = !{!"branch_weights", i32 1000, i32 1}
