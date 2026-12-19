// SPDX-License-Identifier: Apache-2.0
//
// The fiber tests' probes on x86-64, System V (CalleeSavedProbe.hpp). Test support.
//
//     void isolineProbeCalleeSaved(uint64_t const* pattern, uint64_t* observed, void (*callback)(void*),
//                                  void* context);
//     uint64_t isolineReadShadowStackPointer();

#if defined(__APPLE__)
    #define ISOLINE_SYMBOL(name) _##name
#else
    #define ISOLINE_SYMBOL(name) name
#endif

#if defined(__ELF__)
    #define ISOLINE_FUNCTION(name) \
        .globl ISOLINE_SYMBOL(name); \
        .type ISOLINE_SYMBOL(name), @function
    #define ISOLINE_FUNCTION_END(name) .size ISOLINE_SYMBOL(name), .-ISOLINE_SYMBOL(name)
#else
    #define ISOLINE_FUNCTION(name) .globl ISOLINE_SYMBOL(name)
    #define ISOLINE_FUNCTION_END(name)
#endif

    .text

    .p2align 4
    ISOLINE_FUNCTION(isolineProbeCalleeSaved)
ISOLINE_SYMBOL(isolineProbeCalleeSaved):
    .cfi_startproc
    endbr64
    pushq   %rbp
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %rbp, 0
    pushq   %rbx
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %rbx, 0
    pushq   %r12
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %r12, 0
    pushq   %r13
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %r13, 0
    pushq   %r14
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %r14, 0
    pushq   %r15
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %r15, 0
    // observed, kept for after the callback; it also aligns the stack to 16 for the call.
    pushq   %rsi
    .cfi_adjust_cfa_offset 8
    movq    %rdi, %r11
    movq    %rdx, %rax
    movq    %rcx, %rdi
    movq    0(%r11), %rbx
    movq    8(%r11), %rbp
    movq    16(%r11), %r12
    movq    24(%r11), %r13
    movq    32(%r11), %r14
    movq    40(%r11), %r15
    call    *%rax
    movq    (%rsp), %r11
    movq    %rbx, 0(%r11)
    movq    %rbp, 8(%r11)
    movq    %r12, 16(%r11)
    movq    %r13, 24(%r11)
    movq    %r14, 32(%r11)
    movq    %r15, 40(%r11)
    addq    $8, %rsp
    .cfi_adjust_cfa_offset -8
    popq    %r15
    .cfi_adjust_cfa_offset -8
    popq    %r14
    .cfi_adjust_cfa_offset -8
    popq    %r13
    .cfi_adjust_cfa_offset -8
    popq    %r12
    .cfi_adjust_cfa_offset -8
    popq    %rbx
    .cfi_adjust_cfa_offset -8
    popq    %rbp
    .cfi_adjust_cfa_offset -8
    ret
    .cfi_endproc
    ISOLINE_FUNCTION_END(isolineProbeCalleeSaved)

    // rdsspq is a NOP where the thread runs on no shadow stack, which leaves rax 0.
    .p2align 4
    ISOLINE_FUNCTION(isolineReadShadowStackPointer)
ISOLINE_SYMBOL(isolineReadShadowStackPointer):
    .cfi_startproc
    endbr64
    xorl    %eax, %eax
    rdsspq  %rax
    ret
    .cfi_endproc
    ISOLINE_FUNCTION_END(isolineReadShadowStackPointer)

#if defined(__ELF__)
    .section .note.GNU-stack,"",@progbits
    // NT_GNU_PROPERTY_TYPE_0: GNU_PROPERTY_X86_FEATURE_1_AND with IBT (1) and SHSTK (2).
    .section .note.gnu.property,"a",@note
    .p2align 3
    .long   4
    .long   16
    .long   5
    .asciz  "GNU"
    .long   0xc0000002
    .long   4
    .long   3
    .p2align 3
#endif
