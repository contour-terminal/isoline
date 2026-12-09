// SPDX-License-Identifier: Apache-2.0
//
// The arm64 kernels of sharedCopy() and sharedFill() (runtime/SharedBulk.hpp, plan D5): memory.copy on a shared
// memory, as memmove does it, and memory.fill, as memset does it. Machine code is outside the C++ object model,
// so a guest racing with either is no data race in Isoline's own code. AAPCS64: x0 the destination, x1 the
// source (a fill's byte in w1's low 8 bits), x2 the bytes.
//
// void isolineSharedCopyBaseline(std::byte* destination, std::byte const* source, uint64_t bytes);
// void isolineSharedFillBaseline(std::byte* destination, uint8_t value, uint64_t bytes);
//
// arm64 has one tier (SharedBulkTier::Baseline, runtime/SharedCopyArm64Tiers.cpp), which every arm64 core runs:
// AdvSIMD's Q registers are part of the base architecture.
//
// The copy. 64 bytes or more: 64-byte steps through four Q registers (two ldp, two stp), forward (the
// destination at or below the source, or apart) from the start up, backward (the destination above the source
// within the bytes copied) from the end down. A step loads all its bytes before it stores any, and its stores
// never reach a source byte not yet read, so either direction stays overlap-safe whatever the distance: forward,
// a step's stores end at or below the next step's loads; backward, they start above them. Fewer than 64, the
// start or the remainder the steps left: every byte is loaded, as two overlapping halves of the largest power of
// two that fits, before any is stored, so the copy is overlap-safe in either direction; a byte both halves hold
// is stored twice, with the value both loads read where no other agent writes it.
//
// The fill. The byte is broadcast once into q0 (dup), and every store is of q0 or a part of it, so no byte past
// the length is written. Up to 16 bytes: two overlapping halves of the largest power of two that fits; up to
// 128: two or four 16- or 32-byte stores from the start and the end, overlapping. Longer: the first 64 bytes,
// then 128-byte steps of four stp at 64-byte-aligned addresses from the first aligned one after the start,
// while a whole step lies before the last 128 bytes, then the last 128 bytes, overlapping the steps. A byte two
// stores hold is stored twice, with the same value. No DC ZVA: it would serve only a zero byte, its block size
// is the CPU's to state (DCZID_EL0), and a fill a stub hands over never exceeds one 64 KiB granule, where the
// stp loop already takes 6 instructions per 128 bytes against DC ZVA's 4 per 64.
//
// Each entry is a BTI landing pad (bti c, spelt hint #34 so that any assembler takes it; a no-op before
// Armv8.5), and ELF objects carry the GNU property note that marks them BTI and PAC compatible (both kernels are
// leaves that never spill the link register), so a -mbranch-protection build keeps both.

#if defined(__APPLE__)
    #define ISOLINE_SYMBOL(name) _##name
#else
    #define ISOLINE_SYMBOL(name) name
#endif

    .text
    .globl ISOLINE_SYMBOL(isolineSharedCopyBaseline)
#if defined(__ELF__)
    .type ISOLINE_SYMBOL(isolineSharedCopyBaseline), %function
    .hidden ISOLINE_SYMBOL(isolineSharedCopyBaseline)
#elif defined(__APPLE__)
    .private_extern ISOLINE_SYMBOL(isolineSharedCopyBaseline)
#endif
    .p2align 4
ISOLINE_SYMBOL(isolineSharedCopyBaseline):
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
    .size ISOLINE_SYMBOL(isolineSharedCopyBaseline), .-ISOLINE_SYMBOL(isolineSharedCopyBaseline)
#endif

    .globl ISOLINE_SYMBOL(isolineSharedFillBaseline)
#if defined(__ELF__)
    .type ISOLINE_SYMBOL(isolineSharedFillBaseline), %function
    .hidden ISOLINE_SYMBOL(isolineSharedFillBaseline)
#elif defined(__APPLE__)
    .private_extern ISOLINE_SYMBOL(isolineSharedFillBaseline)
#endif
    .p2align 4
ISOLINE_SYMBOL(isolineSharedFillBaseline):
    hint    #34
    dup     v0.16b, w1
    // x4 is the end.
    add     x4, x0, x2
    cmp     x2, #16
    b.ls    10f
    cmp     x2, #64
    b.hi    40f
    cmp     x2, #32
    b.hi    30f
    // 17 to 32 bytes: the first 16 and the last 16, overlapping.
    str     q0, [x0]
    str     q0, [x4, #-16]
    ret
    // 33 to 64 bytes: the first 32 and the last 32, overlapping.
30:
    stp     q0, q0, [x0]
    stp     q0, q0, [x4, #-32]
    ret
40:
    cmp     x2, #128
    b.hi    50f
    // 65 to 128 bytes: the first 64 and the last 64, overlapping.
    stp     q0, q0, [x0]
    stp     q0, q0, [x0, #32]
    stp     q0, q0, [x4, #-64]
    stp     q0, q0, [x4, #-32]
    ret
    // Longer: the first 64 bytes, then 128-byte steps from the first 64-aligned address after the start, x3 + 128,
    // while x2, the bytes from there to the end less 128, stays above zero; each step's first stp moves x3 up to
    // its own start. Then the last 128 bytes, which cover what the steps left.
50:
    stp     q0, q0, [x0]
    stp     q0, q0, [x0, #32]
    and     x3, x0, #-64
    sub     x2, x4, x3
    sub     x3, x3, #64
    subs    x2, x2, #192
    b.ls    58f
51:
    stp     q0, q0, [x3, #128]!
    stp     q0, q0, [x3, #32]
    stp     q0, q0, [x3, #64]
    stp     q0, q0, [x3, #96]
    subs    x2, x2, #128
    b.hi    51b
58:
    stp     q0, q0, [x4, #-128]
    stp     q0, q0, [x4, #-96]
    stp     q0, q0, [x4, #-64]
    stp     q0, q0, [x4, #-32]
    ret
    // Up to 16 bytes: two overlapping halves of the largest power of two that fits.
10:
    cmp     x2, #8
    b.lo    11f
    str     d0, [x0]
    str     d0, [x4, #-8]
    ret
11:
    cmp     x2, #4
    b.lo    12f
    str     s0, [x0]
    str     s0, [x4, #-4]
    ret
12:
    cmp     x2, #2
    b.lo    13f
    str     h0, [x0]
    str     h0, [x4, #-2]
    ret
13:
    cbz     x2, 19f
    strb    w1, [x0]
19:
    ret
#if defined(__ELF__)
    .size ISOLINE_SYMBOL(isolineSharedFillBaseline), .-ISOLINE_SYMBOL(isolineSharedFillBaseline)
#endif

#if defined(__ELF__)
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
