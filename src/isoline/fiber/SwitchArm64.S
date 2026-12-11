// SPDX-License-Identifier: Apache-2.0
//
// The Switch fiber backend's arm64 half (P12 D3, D5), AAPCS64, in GNU syntax; SwitchFiber.cpp is its C++ half
// and declares the ABI:
//
//     struct SwitchFrame { uintptr_t stackPointer; uintptr_t shadowStackPointer; };   // offsets 0 and 8
//     void isolineFiberSwitch(SwitchFrame* save, SwitchFrame const* load);
//     void isolineFiberStart(SwitchFrame* save, SwitchFrame const* load, SwitchEntry const* entry);
//
// isolineFiberSwitch saves the callee-saved registers (x19 to x28, the frame pointer x29, the link register x30,
// and d8 to d15) on the stack it leaves and its stack pointer in save, and resumes the execution load describes,
// which a switch saved the same way: it returns there. isolineFiberStart saves the same, then enters a fresh
// stack: it branches (never returns) to isolineFiberEntry, which calls isolineFiberMain(argument) at the stack's
// top and never returns either. x18, the platform register on Apple, is never touched, and no FP control state
// (FPCR) is switched (D3).
//
// Pointer authentication and BTI (D5): the link register is saved raw and the switch returns with a plain ret,
// so no signature is checked against a stack it did not sign on. The switch routines begin with bti c, as the
// backend seam reaches them through blr; the start routine too, as isolineFiberStart reaches it with br x16,
// which bti c accepts.
//
// The Guarded Control Stack (D5). chkfeat x16 clears bit 0 of x16 where GCS is enabled for the thread, and is a
// NOP that leaves it set elsewhere (on a processor without FEAT_CHK), so the GCS block is skipped there. Where
// it is enabled, each fiber has its own GCS (ShadowStackAllocator.hpp), and the switch moves to load's: gcsss1
// takes the cap token load's pointer names (a fresh stack's, which map_shadow_stack(2) put in its top 8 bytes,
// or the one gcsss2 left when that execution switched out) and marks it in progress, and gcsss2 leaves a valid
// cap token on the stack it left and returns its address, which save records for the switch back. A suspended
// execution's GCS then ends in the return address of its call into the switch, which the ret consumes. A fresh
// stack is never entered by a ret: its GCS holds no return address, so the start routine is reached by a branch,
// and pushes the first one with its own call.
//
// The ELF object carries the GNU property note that marks it BTI, PAC and GCS compatible.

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
        .type ISOLINE_SYMBOL(name), %function; \
        .hidden ISOLINE_SYMBOL(name)
    #define ISOLINE_FUNCTION_END(name) .size ISOLINE_SYMBOL(name), .-ISOLINE_SYMBOL(name)
#else
    #define ISOLINE_FUNCTION(name) \
        .globl ISOLINE_SYMBOL(name); \
        .private_extern ISOLINE_SYMBOL(name)
    #define ISOLINE_FUNCTION_END(name)
#endif

// The size of a saved execution's frame: x19 to x30 and d8 to d15, 20 registers of 8 bytes.
#define FRAME_BYTES 160

    .text

// Saves the callee-saved registers on the stack and the stack pointer in save (x0): what a switch back loads.
.macro SAVE_EXECUTION
    sub     sp, sp, #FRAME_BYTES
    .cfi_adjust_cfa_offset FRAME_BYTES
    stp     x29, x30, [sp, #0]
    .cfi_rel_offset x29, 0
    .cfi_rel_offset x30, 8
    stp     x19, x20, [sp, #16]
    .cfi_rel_offset x19, 16
    .cfi_rel_offset x20, 24
    stp     x21, x22, [sp, #32]
    .cfi_rel_offset x21, 32
    .cfi_rel_offset x22, 40
    stp     x23, x24, [sp, #48]
    .cfi_rel_offset x23, 48
    .cfi_rel_offset x24, 56
    stp     x25, x26, [sp, #64]
    .cfi_rel_offset x25, 64
    .cfi_rel_offset x26, 72
    stp     x27, x28, [sp, #80]
    .cfi_rel_offset x27, 80
    .cfi_rel_offset x28, 88
    stp     d8, d9, [sp, #96]
    .cfi_rel_offset d8, 96
    .cfi_rel_offset d9, 104
    stp     d10, d11, [sp, #112]
    .cfi_rel_offset d10, 112
    .cfi_rel_offset d11, 120
    stp     d12, d13, [sp, #128]
    .cfi_rel_offset d12, 128
    .cfi_rel_offset d13, 136
    stp     d14, d15, [sp, #144]
    .cfi_rel_offset d14, 144
    .cfi_rel_offset d15, 152
    mov     x9, sp
    str     x9, [x0]
.endm

// Moves to load's (x1) Guarded Control Stack, leaving a cap token on the one it leaves, whose address save (x0)
// records; nothing where GCS is not enabled. Clobbers x9, x10 and x16.
.macro SWITCH_GUARDED_CONTROL_STACK
    mov     x16, #1
    hint    #40                         // chkfeat x16
    tbnz    x16, #0, 1f
    ldr     x9, [x1, #8]
    sys     #3, c7, c7, #2, x9          // gcsss1 x9
    sysl    x10, #3, c7, c7, #3         // gcsss2 x10
    str     x10, [x0, #8]
1:
.endm

    .p2align 4
    ISOLINE_FUNCTION(isolineFiberSwitch)
ISOLINE_SYMBOL(isolineFiberSwitch):
    .cfi_startproc
    hint    #34                         // bti c
    SAVE_EXECUTION
    SWITCH_GUARDED_CONTROL_STACK
    // The execution load describes saved the same frame: the unwind rules above hold for it too.
    ldr     x9, [x1]
    mov     sp, x9
    ldp     x29, x30, [sp, #0]
    ldp     x19, x20, [sp, #16]
    ldp     x21, x22, [sp, #32]
    ldp     x23, x24, [sp, #48]
    ldp     x25, x26, [sp, #64]
    ldp     x27, x28, [sp, #80]
    ldp     d8, d9, [sp, #96]
    ldp     d10, d11, [sp, #112]
    ldp     d12, d13, [sp, #128]
    ldp     d14, d15, [sp, #144]
    add     sp, sp, #FRAME_BYTES
    .cfi_adjust_cfa_offset -FRAME_BYTES
    .cfi_restore x29
    .cfi_restore x30
    .cfi_restore x19
    .cfi_restore x20
    .cfi_restore x21
    .cfi_restore x22
    .cfi_restore x23
    .cfi_restore x24
    .cfi_restore x25
    .cfi_restore x26
    .cfi_restore x27
    .cfi_restore x28
    .cfi_restore d8
    .cfi_restore d9
    .cfi_restore d10
    .cfi_restore d11
    .cfi_restore d12
    .cfi_restore d13
    .cfi_restore d14
    .cfi_restore d15
    ret
    .cfi_endproc
    ISOLINE_FUNCTION_END(isolineFiberSwitch)

    .p2align 4
    ISOLINE_FUNCTION(isolineFiberStart)
ISOLINE_SYMBOL(isolineFiberStart):
    .cfi_startproc
    hint    #34                         // bti c
    SAVE_EXECUTION
    SWITCH_GUARDED_CONTROL_STACK
    ldr     x9, [x1]
    mov     sp, x9
    // On the fresh stack, nothing above is the caller's: an unwinder stops here.
    .cfi_undefined x30
    mov     x0, x2
    mov     x29, xzr
    mov     x30, xzr
    adr     x16, ISOLINE_LOCAL(fiberEntry)
    br      x16
    .cfi_endproc
    ISOLINE_FUNCTION_END(isolineFiberStart)

// The fiber's first frame, at the top of its stack (16-aligned), with its argument in x0: it calls
// isolineFiberMain, which never returns. Its return address is undefined, so an unwinder stops here.
    .p2align 4
    ISOLINE_FUNCTION(isolineFiberEntry)
ISOLINE_SYMBOL(isolineFiberEntry):
ISOLINE_LOCAL(fiberEntry):
    .cfi_startproc
    .cfi_undefined x30
    hint    #34                         // bti c: br x16 lands here
    bl      ISOLINE_SYMBOL(isolineFiberMain)
    brk     #1
    .cfi_endproc
    ISOLINE_FUNCTION_END(isolineFiberEntry)

#if defined(__ELF__)
    .section .note.GNU-stack,"",%progbits
    // NT_GNU_PROPERTY_TYPE_0: GNU_PROPERTY_AARCH64_FEATURE_1_AND with BTI (1), PAC (2) and GCS (4).
    .section .note.gnu.property,"a",%note
    .p2align 3
    .long   4
    .long   16
    .long   5
    .asciz  "GNU"
    .long   0xc0000000
    .long   4
    .long   7
    .p2align 3
#endif
