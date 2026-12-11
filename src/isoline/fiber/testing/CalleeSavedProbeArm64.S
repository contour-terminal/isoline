// SPDX-License-Identifier: Apache-2.0
//
// The fiber tests' probes on arm64, AAPCS64 (CalleeSavedProbe.hpp). Test support.
//
//     void isolineProbeCalleeSaved(uint64_t const* pattern, uint64_t* observed, void (*callback)(void*),
//                                  void* context);
//     uint64_t isolineReadShadowStackPointer();
//
// The pattern's slots are x19 to x29 (0 to 10) and d8 to d15 (11 to 18). x18, the platform register on Apple, is
// never touched.

#if defined(__APPLE__)
    #define ISOLINE_SYMBOL(name) _##name
#else
    #define ISOLINE_SYMBOL(name) name
#endif

#if defined(__ELF__)
    #define ISOLINE_FUNCTION(name) \
        .globl ISOLINE_SYMBOL(name); \
        .type ISOLINE_SYMBOL(name), %function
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
    hint    #34                         // bti c
    sub     sp, sp, #176
    .cfi_adjust_cfa_offset 176
    stp     x29, x30, [sp, #0]
    .cfi_rel_offset x29, 0
    .cfi_rel_offset x30, 8
    stp     x19, x20, [sp, #16]
    stp     x21, x22, [sp, #32]
    stp     x23, x24, [sp, #48]
    stp     x25, x26, [sp, #64]
    stp     x27, x28, [sp, #80]
    stp     d8, d9, [sp, #96]
    stp     d10, d11, [sp, #112]
    stp     d12, d13, [sp, #128]
    stp     d14, d15, [sp, #144]
    // observed, kept for after the callback.
    str     x1, [sp, #160]
    mov     x9, x2
    ldp     x19, x20, [x0, #0]
    ldp     x21, x22, [x0, #16]
    ldp     x23, x24, [x0, #32]
    ldp     x25, x26, [x0, #48]
    ldp     x27, x28, [x0, #64]
    ldr     x29, [x0, #80]
    ldp     d8, d9, [x0, #88]
    ldp     d10, d11, [x0, #104]
    ldp     d12, d13, [x0, #120]
    ldp     d14, d15, [x0, #136]
    mov     x0, x3
    blr     x9
    ldr     x9, [sp, #160]
    stp     x19, x20, [x9, #0]
    stp     x21, x22, [x9, #16]
    stp     x23, x24, [x9, #32]
    stp     x25, x26, [x9, #48]
    stp     x27, x28, [x9, #64]
    str     x29, [x9, #80]
    stp     d8, d9, [x9, #88]
    stp     d10, d11, [x9, #104]
    stp     d12, d13, [x9, #120]
    stp     d14, d15, [x9, #136]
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
    add     sp, sp, #176
    .cfi_adjust_cfa_offset -176
    ret
    .cfi_endproc
    ISOLINE_FUNCTION_END(isolineProbeCalleeSaved)

    // chkfeat x16 clears bit 0 where GCS is enabled, and is a NOP that leaves it set elsewhere; GCSPR_EL0 is
    // S3_3_C2_C5_1.
    .p2align 4
    ISOLINE_FUNCTION(isolineReadShadowStackPointer)
ISOLINE_SYMBOL(isolineReadShadowStackPointer):
    .cfi_startproc
    hint    #34                         // bti c
    mov     x0, #0
    mov     x16, #1
    hint    #40                         // chkfeat x16
    tbnz    x16, #0, 1f
    mrs     x0, s3_3_c2_c5_1            // gcspr_el0
1:
    ret
    .cfi_endproc
    ISOLINE_FUNCTION_END(isolineReadShadowStackPointer)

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
