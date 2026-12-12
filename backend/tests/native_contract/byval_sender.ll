; The signatures match clang-18's SysV lowering of byval_oracle.c. Unlike
; receiver.ll's raw aggregate, the pair here does not consume the last GPR.
target triple = "x86_64-unknown-linux-gnu"
%Pair = type { i64, i64 }
%Triple = type { i64, i64, i64 }
%Blob = type { [19 x i8] }
%Aligned = type { [19 x i8], [13 x i8] }

declare i64 @take_pair_c(i64, i64, i64, i64, i64, ptr byval(%Pair) align 8, i64, i64)
declare i64 @take_many_c(i64, i64, i64, i64, i64, i64, i64,
                        ptr byval(%Aligned) align 16, ptr byval(%Blob) align 8,
                        i64, ptr byval(%Triple) align 8, i64)
declare i64 @take_odd_ir(i64, i64, i64, i64, i64, i64, i64,
                         ptr byval([19 x i8]) align 16, i64)

define i64 @send_pair(ptr %pair) {
  %result = call i64 @take_pair_c(i64 1, i64 2, i64 3, i64 4, i64 5,
                                  ptr byval(%Pair) align 8 %pair, i64 61, i64 79)
  ret i64 %result
}

define i64 @send_many(ptr %aligned, ptr %blob, ptr %triple) {
  %result = call i64 @take_many_c(i64 1, i64 2, i64 3, i64 4, i64 5, i64 6, i64 7,
                                  ptr byval(%Aligned) align 16 %aligned,
                                  ptr byval(%Blob) align 8 %blob, i64 101,
                                  ptr byval(%Triple) align 8 %triple, i64 199)
  ret i64 %result
}

; Deliberately odd-size array without the padding a C aligned struct includes.
define i64 @send_odd(ptr %blob) {
  %result = call i64 @take_odd_ir(i64 1, i64 2, i64 3, i64 4, i64 5, i64 6, i64 7,
                                  ptr byval([19 x i8]) align 16 %blob, i64 79)
  ret i64 %result
}

; Exercise the looped copy and all three sub-qword tails in a single call.
declare i64 @take_large_c(i64, ptr byval([127 x i8]) align 8, i64)
define i64 @send_large(ptr %src) {
  %answer = call i64 @take_large_c(i64 17, ptr byval([127 x i8]) align 8 %src, i64 19)
  ret i64 %answer
}
