target triple = "x86_64-unknown-linux-gnu"
%Pair = type { i64, i64 }
%Triple = type { i64, i64, i64 }
%Blob = type { [19 x i8] }
%Aligned = type { [19 x i8], [13 x i8] }

define i64 @take_pair_ir(i64 %a, i64 %b, i64 %c, i64 %d, i64 %e,
                         ptr byval(%Pair) align 8 %pair, i64 %f, i64 %g) {
  %x = load i64, ptr %pair
  %second = getelementptr i64, ptr %pair, i64 1
  %y = load i64, ptr %second
  store i64 0, ptr %pair
  %sub = sub i64 %x, %y
  %mul = mul i64 %sub, %f
  %out = add i64 %mul, %g
  ret i64 %out
}

define i64 @take_many_ir(i64 %a, i64 %b, i64 %c, i64 %d, i64 %e, i64 %f, i64 %g,
                         ptr byval(%Aligned) align 16 %aligned, ptr byval(%Blob) align 8 %blob,
                         i64 %before, ptr byval(%Triple) align 8 %triple, i64 %after) {
  %ai = ptrtoint ptr %aligned to i64
  %lowbits = and i64 %ai, 15
  %aligned_ok = icmp eq i64 %lowbits, 0
  %end = getelementptr i8, ptr %aligned, i64 18
  %ax = load i8, ptr %end
  %x = zext i8 %ax to i64
  %tail = getelementptr i8, ptr %blob, i64 18
  %bx = load i8, ptr %tail
  %y = zext i8 %bx to i64
  %third = getelementptr i64, ptr %triple, i64 2
  %z = load i64, ptr %third
  store i8 0, ptr %end
  store i8 0, ptr %tail
  store i64 0, ptr %third
  %part = sub i64 %x, %y
  %mixed = mul i64 %part, %g
  %diff = sub i64 %before, %after
  %sum = add i64 %mixed, %diff
  %answer = add i64 %sum, %z
  %result = select i1 %aligned_ok, i64 %answer, i64 -1
  ret i64 %result
}

define i64 @take_odd_ir(i64 %a, i64 %b, i64 %c, i64 %d, i64 %e, i64 %f, i64 %g,
                        ptr byval([19 x i8]) align 16 %blob, i64 %tail) {
  %p = ptrtoint ptr %blob to i64
  %low = and i64 %p, 15
  %ok = icmp eq i64 %low, 0
  %last = getelementptr i8, ptr %blob, i64 18
  %ch = load i8, ptr %last
  store i8 0, ptr %last
  %ext = zext i8 %ch to i64
  %scaled = mul i64 %ext, %g
  %sum = add i64 %scaled, %tail
  %result = select i1 %ok, i64 %sum, i64 -1
  ret i64 %result
}
