target triple = "x86_64-unknown-linux-gnu"

%String = type { ptr, i64 }
%Array = type { ptr, ptr }
%ScalarFirst = type { i64, double }
%FloatFirst = type { double, i64 }
%FloatPair = type { double, double }

declare %String @string_at_limit(i64, i64, i64, i64, i64, %String, i64)
declare %FloatPair @pair_at_limit(double, double, double, double, double, double,
                                  double, %FloatPair, double, i64)
declare %FloatFirst @exchange(%ScalarFirst, double, i64)
declare zeroext i8 @negate_if(i1 zeroext, i8 zeroext)
declare i64 @stack_probe(i64, i64, i64, i64, i64, i64, i64)
declare ptr @host_string_slice(ptr)
declare %ScalarFirst @host_mixed(%FloatFirst, i64, double)

define %String @probe_string(%String %s) {
  %r = call %String @string_at_limit(i64 2, i64 3, i64 5, i64 7, i64 11,
                                     %String %s, i64 13)
  ret %String %r
}

define %FloatPair @probe_sse(%FloatPair %s) {
  %r = call %FloatPair @pair_at_limit(double 1.0, double 2.0, double 3.0, double 4.0,
                                       double 5.0, double 6.0, double 7.0, %FloatPair %s,
                                       double 9.0, i64 4)
  ret %FloatPair %r
}

define %ScalarFirst @probe_mixed(%ScalarFirst %x) {
  %r = call %FloatFirst @exchange(%ScalarFirst %x, double -2.0, i64 17)
  %m = call %ScalarFirst @host_mixed(%FloatFirst %r, i64 23, double 0.5)
  ret %ScalarFirst %m
}

define %Array @probe_array(ptr %function, %Array %a, %Array %b, i1 zeroext %take_a) {
  %x = select i1 %take_a, %Array %a, %Array %b
  %r = call %Array %function(%Array %x)
  ret %Array %r
}

; Unlike the Nova-internal value convention, native wrappers take and return
; descriptor addresses. Copy the descriptor result before using it.
define %String @probe_wrapper(%String %s) {
  %slot = alloca %String, align 8
  store %String %s, ptr %slot, align 8
  %result = call ptr @host_string_slice(ptr %slot)
  %copy = load %String, ptr %result, align 8
  ret %String %copy
}

define i64 @probe_narrow(i1 zeroext %flag, i8 zeroext %ch) {
  %v = call zeroext i8 @negate_if(i1 zeroext %flag, i8 zeroext %ch)
  %wide = zext i8 %v to i64
  ret i64 %wide
}

; Every value below is live across a call with an odd number of stack slots.
define i64 @pressure(i64 %x) {
  %a = add i64 %x, 1
  %b = add i64 %x, 2
  %c = add i64 %x, 3
  %d = add i64 %x, 4
  %e = add i64 %x, 5
  %f = add i64 %x, 6
  %g = add i64 %x, 7
  %sum = call i64 @stack_probe(i64 %a, i64 %b, i64 %c, i64 %d, i64 %e, i64 %f, i64 %g)
  %ab = add i64 %a, %b
  %cd = add i64 %c, %d
  %ef = add i64 %e, %f
  %abcd = add i64 %ab, %cd
  %efg = add i64 %ef, %g
  %t = add i64 %abcd, %efg
  %all = add i64 %t, %sum
  ret i64 %all
}

%Triple = type { i64, i64, i64 }
declare void @host_triple(ptr sret(%Triple) align 8, i64, i64)
define i64 @probe_triple() {
  %slot = alloca %Triple, align 8
  call void @host_triple(ptr sret(%Triple) align 8 %slot, i64 100, i64 23)
  %last = getelementptr %Triple, ptr %slot, i64 0, i32 2
  %result = load i64, ptr %last, align 8
  ret i64 %result
}
