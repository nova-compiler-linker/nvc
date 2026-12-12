# SysV AMD64. Do not use C prologues to check the caller's stack alignment.
.text
.globl stack_probe
.type stack_probe, @function
stack_probe:
    movq %rsp, %rax
    andq $15, %rax
    cmpq $8, %rax
    jne .Lbad_alignment
    movq 8(%rsp), %rax
    addq %rdi, %rax
    addq %rsi, %rax
    addq %rdx, %rax
    addq %rcx, %rax
    addq %r8, %rax
    addq %r9, %rax
    # Make incorrectly allocated values live across a caller-clobber visible.
    xorl %edi, %edi
    xorl %esi, %esi
    xorl %edx, %edx
    xorl %ecx, %ecx
    xorl %r8d, %r8d
    xorl %r9d, %r9d
    xorl %r10d, %r10d
    xorl %r11d, %r11d
    ret
.Lbad_alignment:
    movq $-1, %rax
    ret
.size stack_probe, .-stack_probe

.globl check_callee_saves
.type check_callee_saves, @function
check_callee_saves:
    pushq %rbp
    pushq %rbx
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15
    subq $8, %rsp
    movq $0x124, %rbp
    movq $0x235, %rbx
    movq $0x346, %r12
    movq $0x457, %r13
    movq $0x568, %r14
    movq $0x679, %r15
    movl $19, %edi
    call pressure
    cmpq $322, %rax       # 2 * (7 * 19 + 28)
    jne .Lfailed
    cmpq $0x124, %rbp
    jne .Lfailed
    cmpq $0x235, %rbx
    jne .Lfailed
    cmpq $0x346, %r12
    jne .Lfailed
    cmpq $0x457, %r13
    jne .Lfailed
    cmpq $0x568, %r14
    jne .Lfailed
    cmpq $0x679, %r15
    jne .Lfailed
    xorl %eax, %eax
    jmp .Ldone
.Lfailed:
    movl $1, %eax
.Ldone:
    addq $8, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbx
    popq %rbp
    ret
.size check_callee_saves, .-check_callee_saves
.section .note.GNU-stack,"",@progbits

.text
.globl check_sret
.type check_sret, @function
check_sret:
    subq $24, %rsp
    movq %rsp, %rdi
    movl $7, %esi
    movl $3, %edx
    call write_triple
    cmpq %rsp, %rax
    setne %al
    movzbl %al, %eax
    addq $24, %rsp
    ret
.size check_sret, .-check_sret
