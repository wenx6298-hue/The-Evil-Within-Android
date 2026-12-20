.text
.p2align 2
.global w_swap_stack
.hidden w_swap_stack
.type w_swap_stack,%function
w_swap_stack:
    mov x9, sp
    stp x9, x30, [x0]
    stp x19, x20, [x0, #16]
    stp x21, x22, [x0, #32]
    stp x23, x24, [x0, #48]
    stp x25, x26, [x0, #64]
    stp x27, x28, [x0, #80]
    str x29, [x0, #96]
    stp d8, d9, [x0, #104]
    stp d10, d11, [x0, #120]
    stp d12, d13, [x0, #136]
    stp d14, d15, [x0, #152]
    mrs x9, fpcr
    mrs x10, fpsr
    stp x9, x10, [x0, #168]
    ldp x9, x10, [x1, #168]
    msr fpcr, x9
    msr fpsr, x10
    ldp d8, d9, [x1, #104]
    ldp d10, d11, [x1, #120]
    ldp d12, d13, [x1, #136]
    ldp d14, d15, [x1, #152]
    ldp x19, x20, [x1, #16]
    ldp x21, x22, [x1, #32]
    ldp x23, x24, [x1, #48]
    ldp x25, x26, [x1, #64]
    ldp x27, x28, [x1, #80]
    ldr x29, [x1, #96]
    ldp x9, x30, [x1]
    mov sp,x9
    ret
.size w_swap_stack, .-w_swap_stack
.global w_fiber_trampoline
.hidden w_fiber_trampoline
.type w_fiber_trampoline,%function
w_fiber_trampoline:
    mov x0,x19
    b w_fiber_start
.size w_fiber_trampoline, .-w_fiber_trampoline
.section .note.GNU-stack,"",%progbits
