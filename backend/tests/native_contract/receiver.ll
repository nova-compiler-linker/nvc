; Cross-object probes. Do not merge these definitions with sender.ll: compiling
; the two halves with different backends is what makes ABI mistakes observable.
target triple = "x86_64-unknown-linux-gnu"

%String = type { ptr, i64 }
%Array = type { ptr, ptr }
%ScalarFirst = type { i64, double }
%FloatFirst = type { double, i64 }
%FloatPair = type { double, double }

; Raw LLVM aggregates passed by value are NOT a C frontend's explicit byval
; pointer. Five INTEGER arguments leave exactly one GPR for a two-word string.
define %String @string_at_limit(i64 %a, i64 %b, i64 %c, i64 %d, i64 %e,
                                %String %s, i64 %tail) {
  %len = extractvalue %String %s, 1
  %aa = mul i64 %a, 2
  %bb = mul i64 %b, 3
  %cc = mul i64 %c, 5
  %dd = mul i64 %d, 7
  %ee = mul i64 %e, 11
  %tt = mul i64 %tail, 13
  %ab = add i64 %aa, %bb
  %cd = add i64 %cc, %dd
  %abcd = add i64 %ab, %cd
  %et = add i64 %ee, %tt
  %sum = add i64 %abcd, %et
  %n = add i64 %sum, %len
  %result = insertvalue %String %s, i64 %n, 1
  ret %String %result
}

; Raw SSE arguments can likewise straddle the eighth XMM argument and stack.
define %FloatPair @pair_at_limit(double %a, double %b, double %c, double %d,
                                 double %e, double %f, double %g, %FloatPair %pair,
                                 double %tail, i64 %offset) {
  %x = extractvalue %FloatPair %pair, 0
  %y = extractvalue %FloatPair %pair, 1
  %r = fsub double %x, %a
  %s = fadd double %r, %g
  %o = sitofp i64 %offset to double
  %t = fadd double %y, %o
  %u = fsub double %t, %tail
  %p = insertvalue %FloatPair poison, double %s, 0
  %q = insertvalue %FloatPair %p, double %u, 1
  ret %FloatPair %q
}

; Returned via %rax and %xmm0; in the opposite field order from the input.
define %FloatFirst @exchange(%ScalarFirst %v, double %factor, i64 %bias) {
  %x = extractvalue %ScalarFirst %v, 0
  %y = extractvalue %ScalarFirst %v, 1
  %i = add i64 %x, %bias
  %f = fmul double %y, %factor
  %a = insertvalue %FloatFirst poison, double %f, 0
  %b = insertvalue %FloatFirst %a, i64 %i, 1
  ret %FloatFirst %b
}

define %Array @array_identity(%Array %v) {
  %slot = alloca %Array, align 8
  store %Array %v, ptr %slot, align 8
  %out = load %Array, ptr %slot, align 8
  ret %Array %out
}

define zeroext i8 @negate_if(i1 zeroext %flag, i8 zeroext %value) {
  %inv = xor i8 %value, -1
  %result = select i1 %flag, i8 %inv, i8 %value
  ret i8 %result
}

; 32-bit overflow must be detected before any widening of the result.
declare { i32, i1 } @llvm.sadd.with.overflow.i32(i32, i32)
define i64 @signed_sum(i32 %x, i32 %y) {
  %checked = call { i32, i1 } @llvm.sadd.with.overflow.i32(i32 %x, i32 %y)
  %carry = extractvalue { i32, i1 } %checked, 1
  %sum = extractvalue { i32, i1 } %checked, 0
  %wide = sext i32 %sum to i64
  %result = select i1 %carry, i64 4294967296, i64 %wide
  ret i64 %result
}

; The caller provides storage; LLVM models the call as a void return. The
; machine convention also returns the original hidden address in RAX.
%Triple = type { i64, i64, i64 }
define void @write_triple(ptr sret(%Triple) align 8 %dest, i64 %a, i64 %b) {
  %second = getelementptr %Triple, ptr %dest, i64 0, i32 1
  %third = getelementptr %Triple, ptr %dest, i64 0, i32 2
  %total = add i64 %a, %b
  store i64 %a, ptr %dest, align 8
  store i64 %b, ptr %second, align 8
  store i64 %total, ptr %third, align 8
  ret void
}

; When two mixed-class descriptors are swapped around a backedge, a scalar
; scratch register is not enough to implement the parallel copy.
define %ScalarFirst @mixed_roll(i1 zeroext %first, i64 %count,
                               %ScalarFirst %a, %ScalarFirst %b) {
entry:
  %slot = alloca %ScalarFirst, align 8
  br label %loop
loop:
  %n = phi i64 [%count, %entry], [%next, %step]
  %x = phi %ScalarFirst [%a, %entry], [%y, %step]
  %y = phi %ScalarFirst [%b, %entry], [%x, %step]
  %done = icmp eq i64 %n, 0
  br i1 %done, label %exit, label %step
step:
  %next = sub i64 %n, 1
  br label %loop
exit:
  %chosen = select i1 %first, %ScalarFirst %x, %ScalarFirst %y
  store %ScalarFirst %chosen, ptr %slot, align 8
  %out = load %ScalarFirst, ptr %slot, align 8
  ret %ScalarFirst %out
}
