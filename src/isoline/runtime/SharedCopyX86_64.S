// SPDX-License-Identifier: Apache-2.0
//
// The x86-64 kernel of sharedCopy() (runtime/SharedBulk.hpp, plan D5) in GNU syntax: memory.copy on a shared
// memory, as memmove does it. Machine code is outside the C++ object model, so a guest racing with it is no data
// race in Isoline's own code. runtime/SharedCopyX86_64.asm is the same kernel for MASM.
//
// One entry per tier (SharedBulkTier), each void(std::byte* destination, std::byte const* source,
// uint64_t bytes); runtime/SharedCopyX86_64Tiers.cpp names the features each needs, and the runtime picks the
// best the host runs once:
//     isolineSharedCopyEvex512   64-byte zmm steps, opmask tails (AVX-512 F, BW; BMI2)
//     isolineSharedCopyEvex256   the same in 32-byte ymm steps (AVX-512 VL too), for a core whose clock drops
//                                under zmm
//     isolineSharedCopyAvx2      128-byte AVX2 steps, then SSE2's
//     isolineSharedCopySse2      64-byte SSE2 steps, which every x86-64 core runs
//
// Both x86-64 calling conventions, by the target (cmake/IsolineSharedCopyKernel.cmake's abi column): System V
// passes rdi, rsi, rdx; Win64 (MinGW, clang for windows-gnu) passes rcx, rdx, r8 and has rdi, rsi and rbx
// callee-saved, so the SSE2 and AVX2 body saves them, with unwind data, and moves the arguments into System V's
// places. The AVX-512 bodies are leaves that touch no callee-saved register in either convention (DST, SRC and
// LEN name the arguments' registers, rax and r9 to r11 are scratch), so they need no unwind data.
//
// SSE2 and AVX2 (one body, the tier in ecx, or r9d on Win64). Up to 64 bytes: every byte is loaded, as two
// overlapping halves of the largest power of two that fits, before any is stored, so the copy is overlap-safe in
// either direction; a byte both halves hold is stored twice, with the value both loads read where no other agent
// writes it. Longer, forward (the destination at or below the source, or apart): 128-byte AVX2 steps, then
// 64-byte SSE2 steps, from the start up, and one rep movsb from REP_MOVSB_BYTES on, where ERMSB outruns the
// vector loop. Longer, backward (the destination above the source within the bytes copied): the same steps from
// the end down. A step loads all its bytes before it stores any, and its stores never reach a source byte not yet
// read, so the steps are overlap-safe whatever the distance; the last 64 bytes or fewer take the short copy.
// (std; rep movsb has no fast-string microcode backward and moves about a byte a cycle.) Only xmm0 to xmm3 and
// ymm0 to ymm3 are used, volatile in both ABIs; an AVX2 copy ends in vzeroupper.
//
// AVX-512, in vectors of V bytes (64 or 32). Up to V bytes: one load and one store under an opmask of the
// length's low bits (bzhi), so no byte past the length is read or written, and a masked-off byte never faults.
// Up to 4V: two or four vectors, overlapping where the length is no multiple of V, all loaded before any is
// stored. Longer: the first vector and the last four are loaded first; then a loop of four-vector steps, each
// loading all four before storing any, stores at V-aligned destination addresses, from the first aligned one up
// (forward) or from the last aligned one down (backward); last, the five vectors loaded first are stored. Every
// byte the loop does not reach lies in them, and every source byte a store can overwrite was read before it, as
// in the SSE2 body. A forward copy of EVEX_REP_MOVSB_BYTES or more is the SSE2 body's rep movsb. No tier stores
// non-temporally: on Zen 5 a backward zmm copy with streaming stores ran at 21 to 33 GB/s up to 64 MiB against
// 40 to 155 with plain stores, and gained 5 % only at 256 MiB. Registers: r0 to r3
// and r16 to r20 of the width (zmm or ymm) and k1, all volatile in both ABIs; every exit runs vzeroupper.
//
// Every entry is an IBT landing pad (endbr64), and ELF objects carry the GNU property note that marks them IBT
// and shadow-stack compatible, so a -fcf-protection build keeps both.

#define REP_MOVSB_BYTES 65536
// Where an AVX-512 tier's forward copy hands over to rep movsb: Zen 5's fast-string microcode moves 4 to 32 MiB
// at 19 to 30 GB/s against the zmm loop's 45 to 72, ties at 64 MiB, and leads only beyond the last-level cache
// (256 MiB: 10.9 against 7.0 GB/s), measured on a Ryzen 9 9950X3D (avx512-report.md).
#define EVEX_REP_MOVSB_BYTES 67108864

// The arguments' registers (see above), the SSE2 and AVX2 body's tier argument, and a fill's byte (its
// second argument, where a copy's source is).
#if defined(_WIN32)
    #define DST %rcx
    #define SRC %rdx
    #define LEN %r8
    #define TIER_ARGUMENT %r9d
    #define VALUE %edx
    #define VALUE_BYTE %dl
#else
    #define DST %rdi
    #define SRC %rsi
    #define LEN %rdx
    #define TIER_ARGUMENT %ecx
    #define VALUE %esi
    #define VALUE_BYTE %sil
#endif

#if defined(__APPLE__)
    #define ISOLINE_SYMBOL(name) _##name
#else
    #define ISOLINE_SYMBOL(name) name
#endif

#if defined(__ELF__)
    #define ISOLINE_FUNCTION(name) \
        .globl ISOLINE_SYMBOL(name); \
        .type ISOLINE_SYMBOL(name), @function; \
        .hidden ISOLINE_SYMBOL(name)
    #define ISOLINE_FUNCTION_END(name) .size ISOLINE_SYMBOL(name), .-ISOLINE_SYMBOL(name)
#elif defined(__APPLE__)
    #define ISOLINE_FUNCTION(name) \
        .globl ISOLINE_SYMBOL(name); \
        .private_extern ISOLINE_SYMBOL(name)
    #define ISOLINE_FUNCTION_END(name)
#else
    #define ISOLINE_FUNCTION(name) \
        .globl ISOLINE_SYMBOL(name); \
        .def ISOLINE_SYMBOL(name); \
        .scl 2; \
        .type 32; \
        .endef
    #define ISOLINE_FUNCTION_END(name)
#endif

    .text

    // The SSE2 and AVX2 tiers' entries: the tier (0 or 1) in the fourth argument's register, then the body.
    ISOLINE_FUNCTION(isolineSharedCopySse2)
    .p2align 4
ISOLINE_SYMBOL(isolineSharedCopySse2):
    endbr64
    xor     TIER_ARGUMENT, TIER_ARGUMENT
    jmp     ISOLINE_SYMBOL(isolineSharedCopySse2Avx2)
    ISOLINE_FUNCTION_END(isolineSharedCopySse2)

    ISOLINE_FUNCTION(isolineSharedCopyAvx2)
    .p2align 4
ISOLINE_SYMBOL(isolineSharedCopyAvx2):
    endbr64
    mov     $1, TIER_ARGUMENT
    jmp     ISOLINE_SYMBOL(isolineSharedCopySse2Avx2)
    ISOLINE_FUNCTION_END(isolineSharedCopyAvx2)

    ISOLINE_FUNCTION(isolineSharedCopySse2Avx2)
    .p2align 4
ISOLINE_SYMBOL(isolineSharedCopySse2Avx2):
#if defined(_WIN32)
    .seh_proc ISOLINE_SYMBOL(isolineSharedCopySse2Avx2)
#endif
    endbr64
#if defined(_WIN32)
    push    %rdi
    .seh_pushreg %rdi
    push    %rsi
    .seh_pushreg %rsi
    .seh_endprologue
    mov     %rcx, %rdi
    mov     %rdx, %rsi
    mov     %r8, %rdx
    mov     %r9d, %ecx
#endif
    cmp     $64, %rdx
    jbe     70f
    // Backward when the destination lies above the source within the bytes copied (unsigned: a destination
    // below the source wraps to a large distance), so that an overlap reads each byte before writing over it.
    mov     %rdi, %rax
    sub     %rsi, %rax
    cmp     %rdx, %rax
    jb      40f

    // Forward. r8 counts the bytes copied.
    cmp     $REP_MOVSB_BYTES, %rdx
    jae     30f
    xor     %r8d, %r8d
    test    %ecx, %ecx
    jz      20f
10:
    lea     128(%r8), %rax
    cmp     %rdx, %rax
    ja      19f
    vmovdqu (%rsi,%r8), %ymm0
    vmovdqu 32(%rsi,%r8), %ymm1
    vmovdqu 64(%rsi,%r8), %ymm2
    vmovdqu 96(%rsi,%r8), %ymm3
    vmovdqu %ymm0, (%rdi,%r8)
    vmovdqu %ymm1, 32(%rdi,%r8)
    vmovdqu %ymm2, 64(%rdi,%r8)
    vmovdqu %ymm3, 96(%rdi,%r8)
    mov     %rax, %r8
    jmp     10b
19:
    vzeroupper
20:
    mov     %rdx, %rax
    sub     %r8, %rax
    cmp     $64, %rax
    jbe     29f
    movdqu  (%rsi,%r8), %xmm0
    movdqu  16(%rsi,%r8), %xmm1
    movdqu  32(%rsi,%r8), %xmm2
    movdqu  48(%rsi,%r8), %xmm3
    movdqu  %xmm0, (%rdi,%r8)
    movdqu  %xmm1, 16(%rdi,%r8)
    movdqu  %xmm2, 32(%rdi,%r8)
    movdqu  %xmm3, 48(%rdi,%r8)
    add     $64, %r8
    jmp     20b
29:
    // The last 64 bytes or fewer, from r8 on.
    add     %r8, %rdi
    add     %r8, %rsi
    mov     %rax, %rdx
    jmp     70f
30:
    mov     %rdx, %rcx
    rep movsb
    jmp     99f

    // Backward: rdx counts the bytes not yet copied, all below it.
    // Each loop is entered past its test, which it repeats at its foot, so that a step costs one branch.
40:
    test    %ecx, %ecx
    jz      50f
    cmp     $128, %rdx
    jb      49f
41:
    vmovdqu -128(%rsi,%rdx), %ymm0
    vmovdqu -96(%rsi,%rdx), %ymm1
    vmovdqu -64(%rsi,%rdx), %ymm2
    vmovdqu -32(%rsi,%rdx), %ymm3
    vmovdqu %ymm0, -128(%rdi,%rdx)
    vmovdqu %ymm1, -96(%rdi,%rdx)
    vmovdqu %ymm2, -64(%rdi,%rdx)
    vmovdqu %ymm3, -32(%rdi,%rdx)
    sub     $128, %rdx
    cmp     $128, %rdx
    jae     41b
49:
    vzeroupper
50:
    cmp     $64, %rdx
    jbe     70f
51:
    movdqu  -64(%rsi,%rdx), %xmm0
    movdqu  -48(%rsi,%rdx), %xmm1
    movdqu  -32(%rsi,%rdx), %xmm2
    movdqu  -16(%rsi,%rdx), %xmm3
    movdqu  %xmm0, -64(%rdi,%rdx)
    movdqu  %xmm1, -48(%rdi,%rdx)
    movdqu  %xmm2, -32(%rdi,%rdx)
    movdqu  %xmm3, -16(%rdi,%rdx)
    sub     $64, %rdx
    cmp     $64, %rdx
    ja      51b

    // At most 64 bytes, every one loaded before any is stored.
70:
    cmp     $32, %rdx
    jb      71f
    movdqu  (%rsi), %xmm0
    movdqu  16(%rsi), %xmm1
    movdqu  -32(%rsi,%rdx), %xmm2
    movdqu  -16(%rsi,%rdx), %xmm3
    movdqu  %xmm0, (%rdi)
    movdqu  %xmm1, 16(%rdi)
    movdqu  %xmm2, -32(%rdi,%rdx)
    movdqu  %xmm3, -16(%rdi,%rdx)
    jmp     99f
71:
    cmp     $16, %rdx
    jb      72f
    movdqu  (%rsi), %xmm0
    movdqu  -16(%rsi,%rdx), %xmm1
    movdqu  %xmm0, (%rdi)
    movdqu  %xmm1, -16(%rdi,%rdx)
    jmp     99f
72:
    cmp     $8, %rdx
    jb      73f
    mov     (%rsi), %rax
    mov     -8(%rsi,%rdx), %rcx
    mov     %rax, (%rdi)
    mov     %rcx, -8(%rdi,%rdx)
    jmp     99f
73:
    cmp     $4, %rdx
    jb      74f
    mov     (%rsi), %eax
    mov     -4(%rsi,%rdx), %ecx
    mov     %eax, (%rdi)
    mov     %ecx, -4(%rdi,%rdx)
    jmp     99f
74:
    cmp     $2, %rdx
    jb      75f
    movzwl  (%rsi), %eax
    movzwl  -2(%rsi,%rdx), %ecx
    movw    %ax, (%rdi)
    movw    %cx, -2(%rdi,%rdx)
    jmp     99f
75:
    test    %rdx, %rdx
    jz      99f
    movzbl  (%rsi), %eax
    movb    %al, (%rdi)
99:
#if defined(_WIN32)
    pop     %rsi
    pop     %rdi
#endif
    ret
#if defined(_WIN32)
    .seh_endproc
#endif
    ISOLINE_FUNCTION_END(isolineSharedCopySse2Avx2)

    // An AVX-512 tier: \name, in vectors of \width bytes in the \reg registers, whose opmask \kmov moves from
    // \mask (rax, or its low half).
    .macro EVEX_COPY name, reg, width, kmov, mask
    ISOLINE_FUNCTION(\name)
    .p2align 5
ISOLINE_SYMBOL(\name):
    endbr64
    cmp     $\width, LEN
    ja      20f
    // Up to one vector: an opmask of LEN's low bits (bzhi keeps all 64 where LEN is 64).
    mov     $-1, %rax
    bzhi    LEN, %rax, %rax
    \kmov   %\mask, %k1
    vmovdqu8 (SRC), %\reg\()0{%k1}{z}
    vmovdqu8 %\reg\()0, (DST){%k1}
    vzeroupper
    ret
20:
    cmp     $(4 * \width), LEN
    ja      40f
    cmp     $(2 * \width), LEN
    ja      30f
    // Up to two vectors: the first and the last, overlapping.
    vmovdqu64 (SRC), %\reg\()0
    vmovdqu64 -\width(SRC,LEN), %\reg\()1
    vmovdqu64 %\reg\()0, (DST)
    vmovdqu64 %\reg\()1, -\width(DST,LEN)
    vzeroupper
    ret
30:
    // Up to four vectors: the first two and the last two, overlapping.
    vmovdqu64 (SRC), %\reg\()0
    vmovdqu64 \width(SRC), %\reg\()1
    vmovdqu64 -2*\width(SRC,LEN), %\reg\()2
    vmovdqu64 -\width(SRC,LEN), %\reg\()3
    vmovdqu64 %\reg\()0, (DST)
    vmovdqu64 %\reg\()1, \width(DST)
    vmovdqu64 %\reg\()2, -2*\width(DST,LEN)
    vmovdqu64 %\reg\()3, -\width(DST,LEN)
    vzeroupper
    ret
40:
    // Backward when the destination lies above the source within the bytes copied (unsigned, as in the SSE2
    // body).
    mov     DST, %rax
    sub     SRC, %rax
    cmp     LEN, %rax
    jb      60f

    // Forward. r16 holds the first vector, r17 to r20 the last four; r9 is the destination offset of the
    // next step, from the first V-aligned destination address on; the loop ends where the last four begin.
    cmp     $EVEX_REP_MOVSB_BYTES, LEN
    jae     ISOLINE_SYMBOL(isolineSharedCopySse2)
    vmovdqu64 (SRC), %\reg\()16
    vmovdqu64 -\width(SRC,LEN), %\reg\()17
    vmovdqu64 -2*\width(SRC,LEN), %\reg\()18
    vmovdqu64 -3*\width(SRC,LEN), %\reg\()19
    vmovdqu64 -4*\width(SRC,LEN), %\reg\()20
    mov     DST, %r9
    and     $(\width - 1), %r9
    neg     %r9
    add     $\width, %r9
    lea     -4*\width(LEN), %r10
    cmp     %r10, %r9
    jae     49f
    // The loops start on a cache line: 1 % on Zen 5 against a 32-byte start, at 48 KiB.
    .p2align 6
41:
    vmovdqu64 (SRC,%r9), %\reg\()0
    vmovdqu64 \width(SRC,%r9), %\reg\()1
    vmovdqu64 2*\width(SRC,%r9), %\reg\()2
    vmovdqu64 3*\width(SRC,%r9), %\reg\()3
    vmovdqa64 %\reg\()0, (DST,%r9)
    vmovdqa64 %\reg\()1, \width(DST,%r9)
    vmovdqa64 %\reg\()2, 2*\width(DST,%r9)
    vmovdqa64 %\reg\()3, 3*\width(DST,%r9)
    add     $(4 * \width), %r9
    cmp     %r10, %r9
    jb      41b
49:
    vmovdqu64 %\reg\()17, -\width(DST,LEN)
    vmovdqu64 %\reg\()18, -2*\width(DST,LEN)
    vmovdqu64 %\reg\()19, -3*\width(DST,LEN)
    vmovdqu64 %\reg\()20, -4*\width(DST,LEN)
    vmovdqu64 %\reg\()16, (DST)
    vzeroupper
    ret

    // Backward. r16 holds the last vector, r17 to r20 the first four; r9 is the destination offset where the
    // next step ends, from the last V-aligned destination address down; the loop ends where the first four end.
60:
    vmovdqu64 -\width(SRC,LEN), %\reg\()16
    vmovdqu64 (SRC), %\reg\()17
    vmovdqu64 \width(SRC), %\reg\()18
    vmovdqu64 2*\width(SRC), %\reg\()19
    vmovdqu64 3*\width(SRC), %\reg\()20
    lea     (DST,LEN), %r9
    and     $(\width - 1), %r9
    neg     %r9
    add     LEN, %r9
    cmp     $(4 * \width), %r9
    jbe     69f
    .p2align 6
61:
    vmovdqu64 -4*\width(SRC,%r9), %\reg\()0
    vmovdqu64 -3*\width(SRC,%r9), %\reg\()1
    vmovdqu64 -2*\width(SRC,%r9), %\reg\()2
    vmovdqu64 -\width(SRC,%r9), %\reg\()3
    vmovdqa64 %\reg\()0, -4*\width(DST,%r9)
    vmovdqa64 %\reg\()1, -3*\width(DST,%r9)
    vmovdqa64 %\reg\()2, -2*\width(DST,%r9)
    vmovdqa64 %\reg\()3, -\width(DST,%r9)
    sub     $(4 * \width), %r9
    cmp     $(4 * \width), %r9
    ja      61b
69:
    vmovdqu64 %\reg\()17, (DST)
    vmovdqu64 %\reg\()18, \width(DST)
    vmovdqu64 %\reg\()19, 2*\width(DST)
    vmovdqu64 %\reg\()20, 3*\width(DST)
    vmovdqu64 %\reg\()16, -\width(DST,LEN)
    vzeroupper
    ret
    ISOLINE_FUNCTION_END(\name)
    .endm

    EVEX_COPY isolineSharedCopyEvex512, zmm, 64, kmovq, rax
    EVEX_COPY isolineSharedCopyEvex256, ymm, 32, kmovd, eax

    // A fill tier: \name sets LEN bytes from DST to VALUE's low byte, in vectors of \width bytes in the \reg
    // registers, stored by \storeu (any address) and \storea (a \width-aligned one). \kind is sse2, avx2 or
    // evex: how the byte is broadcast, how a fill of one vector or less is stored (scalar halves, or one opmask
    // store whose mask \kmov moves from \mask), and whether the exits run vzeroupper.
    .macro FILL name, kind, reg, width, storeu, storea, kmov=none, mask=none
    ISOLINE_FUNCTION(\name)
    .p2align 5
ISOLINE_SYMBOL(\name):
    endbr64
    .ifc \kind,evex
    vpbroadcastb VALUE, %\reg\()0
    .else
    movzbl  VALUE_BYTE, %eax
    imul    $0x01010101, %eax, %eax
    movd    %eax, %xmm0
    pshufd  $0, %xmm0, %xmm0
    .ifc \kind,avx2
    vpbroadcastd %xmm0, %ymm0
    .endif
    .endif
    cmp     $\width, LEN
    ja      20f
    .ifc \kind,evex
    // Up to one vector: one store under an opmask of LEN's low bits.
    mov     $-1, %rax
    bzhi    LEN, %rax, %rax
    \kmov   %\mask, %k1
    vmovdqu8 %\reg\()0, (DST){%k1}
    vzeroupper
    ret
    .else
    // Up to one vector: two overlapping halves of the largest power of two that fits.
    mov     %eax, %r9d
    shl     $32, %rax
    or      %r9, %rax
    .ifc \kind,avx2
    cmp     $16, LEN
    jb      12f
    vmovdqu %xmm0, (DST)
    vmovdqu %xmm0, -16(DST,LEN)
    vzeroupper
    ret
12:
    .endif
    cmp     $8, LEN
    jb      13f
    mov     %rax, (DST)
    mov     %rax, -8(DST,LEN)
    jmp     19f
13:
    cmp     $4, LEN
    jb      14f
    mov     %eax, (DST)
    mov     %eax, -4(DST,LEN)
    jmp     19f
14:
    cmp     $2, LEN
    jb      15f
    mov     %ax, (DST)
    mov     %ax, -2(DST,LEN)
    jmp     19f
15:
    test    LEN, LEN
    jz      19f
    mov     %al, (DST)
19:
    .ifc \kind,avx2
    vzeroupper
    .endif
    ret
    .endif
20:
    cmp     $(4 * \width), LEN
    ja      40f
    cmp     $(2 * \width), LEN
    ja      30f
    // Up to two vectors: the first and the last, overlapping.
    \storeu %\reg\()0, (DST)
    \storeu %\reg\()0, -\width(DST,LEN)
    jmp     49f
30:
    // Up to four vectors: the first two and the last two, overlapping.
    \storeu %\reg\()0, (DST)
    \storeu %\reg\()0, \width(DST)
    \storeu %\reg\()0, -2*\width(DST,LEN)
    \storeu %\reg\()0, -\width(DST,LEN)
    jmp     49f
40:
    // Longer: the first vector; four-vector steps at \width-aligned addresses from the first aligned one on,
    // while a whole step lies before the last four vectors; then the last four, overlapping the steps.
    \storeu %\reg\()0, (DST)
    mov     DST, %r9
    and     $(\width - 1), %r9
    neg     %r9
    add     $\width, %r9
    lea     -4*\width(LEN), %r10
    cmp     %r10, %r9
    jae     48f
    .p2align 6
41:
    \storea %\reg\()0, (DST,%r9)
    \storea %\reg\()0, \width(DST,%r9)
    \storea %\reg\()0, 2*\width(DST,%r9)
    \storea %\reg\()0, 3*\width(DST,%r9)
    add     $(4 * \width), %r9
    cmp     %r10, %r9
    jb      41b
48:
    \storeu %\reg\()0, -4*\width(DST,LEN)
    \storeu %\reg\()0, -3*\width(DST,LEN)
    \storeu %\reg\()0, -2*\width(DST,LEN)
    \storeu %\reg\()0, -\width(DST,LEN)
49:
    .ifnc \kind,sse2
    vzeroupper
    .endif
    ret
    ISOLINE_FUNCTION_END(\name)
    .endm

    FILL isolineSharedFillSse2, sse2, xmm, 16, movdqu, movdqa
    FILL isolineSharedFillAvx2, avx2, ymm, 32, vmovdqu, vmovdqa
    FILL isolineSharedFillEvex256, evex, ymm, 32, vmovdqu64, vmovdqa64, kmovd, eax
    FILL isolineSharedFillEvex512, evex, zmm, 64, vmovdqu64, vmovdqa64, kmovq, rax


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
