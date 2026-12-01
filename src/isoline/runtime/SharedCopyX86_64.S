// SPDX-License-Identifier: Apache-2.0
//
// The x86-64 kernel of sharedCopy() (runtime/SharedBulk.hpp, plan D5): memory.copy on a shared memory, as
// memmove does it, in one rep movsb each way. Machine code is outside the C++ object model, so a guest racing
// with it is no data race in Isoline's own code. System V: rdi the destination, rsi the source, rdx the bytes.
//
// void isolineSharedCopyKernel(std::byte* destination, std::byte const* source, uint64_t bytes);

#if defined(__APPLE__)
    #define ISOLINE_SYMBOL(name) _##name
#else
    #define ISOLINE_SYMBOL(name) name
#endif

    .text
    .globl ISOLINE_SYMBOL(isolineSharedCopyKernel)
#if !defined(__APPLE__)
    .type ISOLINE_SYMBOL(isolineSharedCopyKernel), @function
    .hidden ISOLINE_SYMBOL(isolineSharedCopyKernel)
#else
    .private_extern ISOLINE_SYMBOL(isolineSharedCopyKernel)
#endif
    .p2align 4
ISOLINE_SYMBOL(isolineSharedCopyKernel):
    mov     %rdx, %rcx
    // Forward unless the destination lies above the source within the bytes copied (unsigned: a destination
    // below the source wraps to a large distance), so that an overlap reads each byte before writing over it.
    mov     %rdi, %rax
    sub     %rsi, %rax
    cmp     %rdx, %rax
    jb      1f
    rep movsb
    ret
1:
    // Backward: from the last byte down, with the direction flag set, and cleared again as the ABI requires.
    lea     -1(%rsi,%rdx), %rsi
    lea     -1(%rdi,%rdx), %rdi
    std
    rep movsb
    cld
    ret
#if !defined(__APPLE__)
    .size ISOLINE_SYMBOL(isolineSharedCopyKernel), .-ISOLINE_SYMBOL(isolineSharedCopyKernel)
    .section .note.GNU-stack,"",@progbits
#endif
