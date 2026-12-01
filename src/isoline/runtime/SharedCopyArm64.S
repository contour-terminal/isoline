// SPDX-License-Identifier: Apache-2.0
//
// The arm64 kernel of sharedCopy() (runtime/SharedBulk.hpp, plan D5): memory.copy on a shared memory, as
// memmove does it, 16 bytes a step through ldp/stp, then byte by byte. Machine code is outside the C++ object
// model, so a guest racing with it is no data race in Isoline's own code. AAPCS64: x0 the destination, x1 the
// source, x2 the bytes.
//
// void isolineSharedCopyKernel(std::byte* destination, std::byte const* source, uint64_t bytes, uint32_t tier);
// uint32_t isolineSharedCopyHostTier();
//
// arm64 has one tier (SharedCopyTier::Baseline): the kernel ignores its tier, and isolineSharedCopyHostTier()
// returns 0.
//
// A step loads all 16 bytes before it stores any, so either direction stays overlap-safe whatever the distance:
// forward, a step's stores end at or below the next step's loads; backward, they start above them.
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
    // Backward when the destination lies above the source within the bytes copied (unsigned: a destination
    // below the source wraps to a large distance).
    sub     x3, x0, x1
    cmp     x3, x2
    b.lo    3f
1:
    cmp     x2, #16
    b.lo    2f
    ldp     x4, x5, [x1], #16
    stp     x4, x5, [x0], #16
    sub     x2, x2, #16
    b       1b
2:
    cbz     x2, 9f
    ldrb    w4, [x1], #1
    strb    w4, [x0], #1
    sub     x2, x2, #1
    b       2b
3:
    add     x1, x1, x2
    add     x0, x0, x2
4:
    cmp     x2, #16
    b.lo    5f
    ldp     x4, x5, [x1, #-16]!
    stp     x4, x5, [x0, #-16]!
    sub     x2, x2, #16
    b       4b
5:
    cbz     x2, 9f
    ldrb    w4, [x1, #-1]!
    strb    w4, [x0, #-1]!
    sub     x2, x2, #1
    b       5b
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
