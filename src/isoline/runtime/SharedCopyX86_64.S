// SPDX-License-Identifier: Apache-2.0
//
// The x86-64 kernel of sharedCopy() (runtime/SharedBulk.hpp, plan D5) in GNU syntax: memory.copy on a shared
// memory, as memmove does it. Machine code is outside the C++ object model, so a guest racing with it is no data
// race in Isoline's own code. runtime/SharedCopyX86_64.asm is the same kernel for MASM.
//
// void isolineSharedCopyKernel(std::byte* destination, std::byte const* source, uint64_t bytes, uint32_t tier);
// uint32_t isolineSharedCopyHostTier();
//
// Both x86-64 calling conventions, by the target (cmake/IsolineSharedCopyKernel.cmake's abi column): System V
// passes rdi, rsi, rdx, rcx; Win64 (MinGW, clang for windows-gnu) passes rcx, rdx, r8, r9 and has rdi, rsi and
// rbx callee-saved, so its prologues save them, with unwind data, and move the arguments into System V's places.
//
// The tier (SharedCopyTier) is 0 for SSE2, which every x86-64 core has, and 1 for AVX2;
// isolineSharedCopyHostTier() reports the best the host runs (CPUID, and XGETBV for the OS's YMM state).
//
// Up to 64 bytes: every byte is loaded, as two overlapping halves of the largest power of two that fits, before
// any is stored, so the copy is overlap-safe in either direction; a byte both halves hold is stored twice, with
// the value both loads read where no other agent writes it. Longer, forward (the destination at or below
// the source, or apart): 128-byte AVX2 steps, then 64-byte SSE2 steps, from the start up, and one rep movsb from
// REP_MOVSB_BYTES on, where ERMSB outruns the vector loop. Longer, backward (the destination above the source
// within the bytes copied): the same steps from the end down. A step loads all its bytes before it stores any,
// and its stores never reach a source byte not yet read, so the steps are overlap-safe whatever the distance; the
// last 64 bytes or fewer take the short copy. (std; rep movsb has no fast-string microcode backward and moves
// about a byte a cycle.) Only xmm0 to xmm3 and ymm0 to ymm3 are used, volatile in both ABIs; an AVX2 copy ends
// in vzeroupper.
//
// Every entry is an IBT landing pad (endbr64), and ELF objects carry the GNU property note that marks them IBT
// and shadow-stack compatible, so a -fcf-protection build keeps both.

#define REP_MOVSB_BYTES 65536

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

    ISOLINE_FUNCTION(isolineSharedCopyKernel)
    .p2align 4
ISOLINE_SYMBOL(isolineSharedCopyKernel):
#if defined(_WIN32)
    .seh_proc ISOLINE_SYMBOL(isolineSharedCopyKernel)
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
    ISOLINE_FUNCTION_END(isolineSharedCopyKernel)

    ISOLINE_FUNCTION(isolineSharedCopyHostTier)
    .p2align 4
ISOLINE_SYMBOL(isolineSharedCopyHostTier):
#if defined(_WIN32)
    .seh_proc ISOLINE_SYMBOL(isolineSharedCopyHostTier)
#endif
    endbr64
    push    %rbx
#if defined(_WIN32)
    .seh_pushreg %rbx
    .seh_endprologue
#endif
    // AVX2 needs the CPU's AVX (CPUID.1:ECX.28) and OSXSAVE (ECX.27), the OS saving XMM and YMM state (XCR0
    // bits 1 and 2), and the CPU's AVX2 (CPUID.(7,0):EBX.5). Leaf 7 exists only where leaf 0 reports a maximum
    // of at least 7: above the maximum, a CPU answers with the data of its highest basic leaf.
    xor     %eax, %eax
    cpuid
    cmp     $7, %eax
    jb      1f
    mov     $1, %eax
    cpuid
    mov     %ecx, %r8d
    and     $0x18000000, %r8d
    cmp     $0x18000000, %r8d
    jne     1f
    xor     %ecx, %ecx
    xgetbv
    and     $6, %eax
    cmp     $6, %eax
    jne     1f
    mov     $7, %eax
    xor     %ecx, %ecx
    cpuid
    test    $0x20, %ebx
    jz      1f
    mov     $1, %eax
    pop     %rbx
    ret
1:
    xor     %eax, %eax
    pop     %rbx
    ret
#if defined(_WIN32)
    .seh_endproc
#endif
    ISOLINE_FUNCTION_END(isolineSharedCopyHostTier)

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
