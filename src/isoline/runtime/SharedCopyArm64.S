// SPDX-License-Identifier: Apache-2.0
//
// The arm64 kernel of sharedCopy() (runtime/SharedBulk.hpp, plan D5): memory.copy on a shared memory, as
// memmove does it. Machine code is outside the C++ object model, so a guest racing with it is no data race in
// Isoline's own code. AAPCS64: x0 the destination, x1 the source, x2 the bytes.
//
// void isolineSharedCopyKernel(std::byte* destination, std::byte const* source, uint64_t bytes, uint32_t tier);
// uint32_t isolineSharedCopyHostTier();
//
// arm64 has one tier (SharedCopyTier::Baseline): the kernel ignores its tier, and isolineSharedCopyHostTier()
// returns 0.
//
// 64 bytes or more: 64-byte steps through four Q registers (two ldp, two stp), forward (the destination at or
// below the source, or apart) from the start up, backward (the destination above the source within the bytes
// copied) from the end down. A step loads all its bytes before it stores any, and its stores never reach a
// source byte not yet read, so either direction stays overlap-safe whatever the distance: forward, a step's
// stores end at or below the next step's loads; backward, they start above them. Fewer than 64, the start or
// the remainder the steps left: every byte is loaded, as two overlapping halves of the largest power of two
// that fits, before any is stored, so the copy is overlap-safe in either direction; a byte both halves hold is
// stored twice, with the value both loads read where no other agent writes it.
//
// The entry is a BTI landing pad (bti c, spelt hint #34 so that any assembler takes it; a no-op before
// Armv8.5), and ELF objects carry the GNU property note that marks them BTI and PAC compatible (the kernel is a
// leaf that never spills the link register), so a -mbranch-protection build keeps both.

#if defined(__APPLE__)
    #define ISOLINE_SYMBOL(name) _##name
#else
    #define ISOLINE_SYMBOL(name) name
#endif

    .text
    .globl ISOLINE_SYMBOL(isolineSharedCopyKernel)
#if defined(__ELF__)
    .type ISOLINE_SYMBOL(isolineSharedCopyKernel), %function
    .hidden ISOLINE_SYMBOL(isolineSharedCopyKernel)
#elif defined(__APPLE__)
    .private_extern ISOLINE_SYMBOL(isolineSharedCopyKernel)
#endif
    .p2align 4
ISOLINE_SYMBOL(isolineSharedCopyKernel):
    hint    #34
    cmp     x2, #64
    b.lo    70f
    // Backward when the destination lies above the source within the bytes copied (unsigned: a destination
    // below the source wraps to a large distance). Each loop counts x2 down from the bytes less 64, so that
    // its foot tests and branches once; the remainder, below 64, is x2 plus 64 after it.
    sub     x3, x0, x1
    cmp     x3, x2
    b.lo    40f
    sub     x2, x2, #64
1:
    ldp     q2, q3, [x1, #32]
    ldp     q0, q1, [x1], #64
    stp     q2, q3, [x0, #32]
    stp     q0, q1, [x0], #64
    subs    x2, x2, #64
    b.hs    1b
    add     x2, x2, #64
    b       70f
    // Backward: x0 and x1 run down from the ends; the remainder is at the start.
40:
    add     x1, x1, x2
    add     x0, x0, x2
    sub     x2, x2, #64
41:
    ldp     q0, q1, [x1, #-32]
    ldp     q2, q3, [x1, #-64]!
    stp     q0, q1, [x0, #-32]
    stp     q2, q3, [x0, #-64]!
    subs    x2, x2, #64
    b.hs    41b
    add     x2, x2, #64
    sub     x1, x1, x2
    sub     x0, x0, x2
    // Fewer than 64 bytes from x1 to x0, every one loaded before any is stored; x3 and x4 are the ends.
70:
    add     x3, x1, x2
    add     x4, x0, x2
    cmp     x2, #32
    b.lo    71f
    ldp     q0, q1, [x1]
    ldp     q2, q3, [x3, #-32]
    stp     q0, q1, [x0]
    stp     q2, q3, [x4, #-32]
    ret
71:
    cmp     x2, #16
    b.lo    72f
    ldr     q0, [x1]
    ldr     q1, [x3, #-16]
    str     q0, [x0]
    str     q1, [x4, #-16]
    ret
72:
    cmp     x2, #8
    b.lo    73f
    ldr     x5, [x1]
    ldr     x6, [x3, #-8]
    str     x5, [x0]
    str     x6, [x4, #-8]
    ret
73:
    cmp     x2, #4
    b.lo    74f
    ldr     w5, [x1]
    ldr     w6, [x3, #-4]
    str     w5, [x0]
    str     w6, [x4, #-4]
    ret
74:
    cmp     x2, #2
    b.lo    75f
    ldrh    w5, [x1]
    ldrh    w6, [x3, #-2]
    strh    w5, [x0]
    strh    w6, [x4, #-2]
    ret
75:
    cbz     x2, 9f
    ldrb    w5, [x1]
    strb    w5, [x0]
9:
    ret
#if defined(__ELF__)
    .size ISOLINE_SYMBOL(isolineSharedCopyKernel), .-ISOLINE_SYMBOL(isolineSharedCopyKernel)
#endif

    .globl ISOLINE_SYMBOL(isolineSharedCopyHostTier)
#if defined(__ELF__)
    .type ISOLINE_SYMBOL(isolineSharedCopyHostTier), %function
    .hidden ISOLINE_SYMBOL(isolineSharedCopyHostTier)
#elif defined(__APPLE__)
    .private_extern ISOLINE_SYMBOL(isolineSharedCopyHostTier)
#endif
    .p2align 2
ISOLINE_SYMBOL(isolineSharedCopyHostTier):
    hint    #34
    mov     w0, #0
    ret
#if defined(__ELF__)
    .size ISOLINE_SYMBOL(isolineSharedCopyHostTier), .-ISOLINE_SYMBOL(isolineSharedCopyHostTier)
    .section .note.GNU-stack,"",%progbits
    // NT_GNU_PROPERTY_TYPE_0: GNU_PROPERTY_AARCH64_FEATURE_1_AND with BTI (1) and PAC (2).
    .section .note.gnu.property,"a",%note
    .p2align 3
    .long   4
    .long   16
    .long   5
    .asciz  "GNU"
    .long   0xc0000000
    .long   4
    .long   3
    .p2align 3
#endif
