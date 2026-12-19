// SPDX-License-Identifier: Apache-2.0
//
// The Switch fiber backend's x86-64 half (P12 D3, D5), System V, in GNU syntax; SwitchFiber.cpp is its C++ half
// and declares the ABI:
//
//     struct SwitchFrame { uintptr_t stackPointer; uintptr_t shadowStackPointer; };   // offsets 0 and 8
//     void isolineFiberSwitch(SwitchFrame* save, SwitchFrame const* load);
//     void isolineFiberStart(SwitchFrame* save, SwitchFrame const* load, SwitchEntry const* entry);
//
// isolineFiberSwitch saves the callee-saved registers (rbx, rbp, r12 to r15) on the stack it leaves and its
// stack pointer in save, and resumes the execution load describes, which a switch saved the same way: it returns
// there. isolineFiberStart saves the same, then enters a fresh stack: it jumps (never returns) to
// isolineFiberEntry, which calls isolineFiberMain(argument) at the stack's top and never returns either. No FP
// control state is switched (D3): MXCSR and the x87 control word are the thread's, and saving the whole MXCSR
// would roll back the sticky flags another fiber raised.
//
// Shadow stacks (CET, D5). rdsspq reads the shadow-stack pointer, and is a NOP that leaves rax 0 where the
// process runs on none, so the shadow-stack block is skipped there. Where it runs on one, each fiber has its own
// shadow stack (ShadowStackAllocator.hpp), and the switch moves to load's: rstorssp consumes the restore token
// 8 bytes below load's shadow-stack pointer (a fresh stack's, which map_shadow_stack(2) put at its top, or the
// one saveprevssp left when that execution switched out), and saveprevssp leaves a restore token below the
// pointer it left, which save records for the switch back. A suspended execution's shadow stack then ends in the
// return address of its call into the switch, which the ret consumes. A fresh stack is never entered by a ret:
// its shadow stack holds no return address, so the start routine is reached by a jump, and pushes the first one
// with its own call.
//
// Every global entry, and the start routine an indirect jump reaches, is an IBT landing pad (endbr64), and the
// ELF object carries the GNU property note that marks it IBT and shadow-stack compatible.

#if defined(__APPLE__)
    #define ISOLINE_SYMBOL(name) _##name
    #define ISOLINE_LOCAL(name) L##name
#else
    #define ISOLINE_SYMBOL(name) name
    #define ISOLINE_LOCAL(name) .L##name
#endif

#if defined(__ELF__)
    #define ISOLINE_FUNCTION(name) \
        .globl ISOLINE_SYMBOL(name); \
        .type ISOLINE_SYMBOL(name), @function; \
        .hidden ISOLINE_SYMBOL(name)
    #define ISOLINE_FUNCTION_END(name) .size ISOLINE_SYMBOL(name), .-ISOLINE_SYMBOL(name)
    #define ISOLINE_CALL_TARGET(name) ISOLINE_SYMBOL(name)@PLT
#else
    #define ISOLINE_FUNCTION(name) \
        .globl ISOLINE_SYMBOL(name); \
        .private_extern ISOLINE_SYMBOL(name)
    #define ISOLINE_FUNCTION_END(name)
    #define ISOLINE_CALL_TARGET(name) ISOLINE_SYMBOL(name)
#endif

    .text

// Saves the callee-saved registers on the stack and the stack pointer in save (rdi): what a switch back pops.
.macro SAVE_EXECUTION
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
    movq    %rsp, (%rdi)
.endm

// Moves to load's (rsi) shadow stack, leaving a restore token on the one it leaves, whose pointer save (rdi)
// records; nothing where the process runs on no shadow stack. Clobbers rax and rcx.
.macro SWITCH_SHADOW_STACK
    xorl    %eax, %eax
    rdsspq  %rax
    testq   %rax, %rax
    jz      1f
    movq    8(%rsi), %rcx
    rstorssp -8(%rcx)
    saveprevssp
    movq    %rax, 8(%rdi)
1:
.endm

    .p2align 4
    ISOLINE_FUNCTION(isolineFiberSwitch)
ISOLINE_SYMBOL(isolineFiberSwitch):
    .cfi_startproc
    endbr64
    SAVE_EXECUTION
    SWITCH_SHADOW_STACK
    // The execution load describes saved the same frame: the unwind rules above hold for it too.
    movq    (%rsi), %rsp
    popq    %r15
    .cfi_adjust_cfa_offset -8
    .cfi_restore %r15
    popq    %r14
    .cfi_adjust_cfa_offset -8
    .cfi_restore %r14
    popq    %r13
    .cfi_adjust_cfa_offset -8
    .cfi_restore %r13
    popq    %r12
    .cfi_adjust_cfa_offset -8
    .cfi_restore %r12
    popq    %rbx
    .cfi_adjust_cfa_offset -8
    .cfi_restore %rbx
    popq    %rbp
    .cfi_adjust_cfa_offset -8
    .cfi_restore %rbp
    ret
    .cfi_endproc
    ISOLINE_FUNCTION_END(isolineFiberSwitch)

    .p2align 4
    ISOLINE_FUNCTION(isolineFiberStart)
ISOLINE_SYMBOL(isolineFiberStart):
    .cfi_startproc
    endbr64
    SAVE_EXECUTION
    SWITCH_SHADOW_STACK
    movq    (%rsi), %rsp
    // On the fresh stack, nothing above is the caller's: an unwinder stops here.
    .cfi_undefined %rip
    movq    %rdx, %rdi
    xorl    %ebp, %ebp
    leaq    ISOLINE_LOCAL(fiberEntry)(%rip), %rax
    jmp     *%rax
    .cfi_endproc
    ISOLINE_FUNCTION_END(isolineFiberStart)

// The fiber's first frame, at the top of its stack (16-aligned), with its argument in rdi: it calls
// isolineFiberMain, which never returns. Its return address is undefined, so an unwinder stops here.
    .p2align 4
    ISOLINE_FUNCTION(isolineFiberEntry)
ISOLINE_SYMBOL(isolineFiberEntry):
ISOLINE_LOCAL(fiberEntry):
    .cfi_startproc
    .cfi_undefined %rip
    endbr64
    call    ISOLINE_CALL_TARGET(isolineFiberMain)
    ud2
    .cfi_endproc
    ISOLINE_FUNCTION_END(isolineFiberEntry)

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
