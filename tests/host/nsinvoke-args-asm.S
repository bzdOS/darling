.text
.globl host_invoke_with_regs
.type host_invoke_with_regs,@function
host_invoke_with_regs:
    push %rbp
    movq %rsp, %rbp
    push %rbx
    push %r12
    push %r13
    push %r14
    push %r15
    subq $8, %rsp
    movq %rdi, %r9
    movabsq $0x123456789abcdef0, %rbx
    movabsq $0x1111111111111111, %r12
    movabsq $0x2222222222222222, %r13
    movabsq $0x3333333333333333, %r14
    movabsq $0x4444444444444444, %r15
    movq %r9, %rdi
    call ___invoke__
    xorl %eax, %eax
    movabsq $0x123456789abcdef0, %r10
    cmpq %r10, %rbx
    je 1f
    orl $1, %eax
1:  movabsq $0x1111111111111111, %r10
    cmpq %r10, %r12
    je 2f
    orl $2, %eax
2:  movabsq $0x2222222222222222, %r10
    cmpq %r10, %r13
    je 3f
    orl $4, %eax
3:  movabsq $0x3333333333333333, %r10
    cmpq %r10, %r14
    je 4f
    orl $8, %eax
4:  movabsq $0x4444444444444444, %r10
    cmpq %r10, %r15
    je 5f
    orl $16, %eax
5:  addq $8, %rsp
    pop %r15
    pop %r14
    pop %r13
    pop %r12
    pop %rbx
    pop %rbp
    ret
.size host_invoke_with_regs, .-host_invoke_with_regs

.globl ___objc_personality_v0
___objc_personality_v0:
    ret

.globl _objc_msgSend
_objc_msgSend:
    ret

.globl _objc_msgSend_stret
_objc_msgSend_stret:
    ret

.globl ___block_forwarding__
___block_forwarding__:
    ret

.globl _NSInvocationABIPackReturn
_NSInvocationABIPackReturn:
    jmp NSInvocationABIPackReturn

.globl _NSInvocationABIReturnUsesX87
_NSInvocationABIReturnUsesX87:
    jmp NSInvocationABIReturnUsesX87
