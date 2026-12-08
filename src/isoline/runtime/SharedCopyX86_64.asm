; SPDX-License-Identifier: Apache-2.0
;
; The x86-64 kernel of sharedCopy() (runtime/SharedBulk.hpp, plan D5) for MASM (ml64, llvm-ml): memory.copy on
; a shared memory, as memmove does it. Machine code is outside the C++ object model, so a guest racing with it is
; no data race in Isoline's own code. runtime/SharedCopyX86_64.S is the same kernel in GNU syntax, and its
; comment describes the copy's shape; this one follows it step for step.
;
; void isolineSharedCopyKernel(std::byte* destination, std::byte const* source, uint64_t bytes, uint32_t tier);
; uint32_t isolineSharedCopyHostTier();
;
; Win64: rcx, rdx, r8, r9. rdi, rsi and rbx are callee-saved, so the prologues save them, with unwind data, and
; the kernel moves its arguments into rep movsb's places (rdi the destination, rsi the source, rdx the bytes,
; ecx the tier). Only xmm0 to xmm3 and ymm0 to ymm3 are used, which Win64 leaves volatile.

REP_MOVSB_BYTES EQU 65536

.code

PUBLIC isolineSharedCopyKernel
PUBLIC isolineSharedCopyHostTier

ALIGN 16
isolineSharedCopyKernel PROC FRAME
    push    rdi
    .pushreg rdi
    push    rsi
    .pushreg rsi
    .endprolog
    mov     rdi, rcx
    mov     rsi, rdx
    mov     rdx, r8
    mov     ecx, r9d
    cmp     rdx, 64
    jbe     short_copy
    ; Backward when the destination lies above the source within the bytes copied (unsigned: a destination
    ; below the source wraps to a large distance), so that an overlap reads each byte before writing over it.
    mov     rax, rdi
    sub     rax, rsi
    cmp     rax, rdx
    jb      backward

    ; Forward. r8 counts the bytes copied.
    cmp     rdx, REP_MOVSB_BYTES
    jae     forward_rep
    xor     r8d, r8d
    test    ecx, ecx
    jz      forward64
forward128:
    lea     rax, [r8 + 128]
    cmp     rax, rdx
    ja      forward128_done
    vmovdqu ymm0, ymmword ptr [rsi + r8]
    vmovdqu ymm1, ymmword ptr [rsi + r8 + 32]
    vmovdqu ymm2, ymmword ptr [rsi + r8 + 64]
    vmovdqu ymm3, ymmword ptr [rsi + r8 + 96]
    vmovdqu ymmword ptr [rdi + r8], ymm0
    vmovdqu ymmword ptr [rdi + r8 + 32], ymm1
    vmovdqu ymmword ptr [rdi + r8 + 64], ymm2
    vmovdqu ymmword ptr [rdi + r8 + 96], ymm3
    mov     r8, rax
    jmp     forward128
forward128_done:
    vzeroupper
forward64:
    mov     rax, rdx
    sub     rax, r8
    cmp     rax, 64
    jbe     forward_tail
    movdqu  xmm0, xmmword ptr [rsi + r8]
    movdqu  xmm1, xmmword ptr [rsi + r8 + 16]
    movdqu  xmm2, xmmword ptr [rsi + r8 + 32]
    movdqu  xmm3, xmmword ptr [rsi + r8 + 48]
    movdqu  xmmword ptr [rdi + r8], xmm0
    movdqu  xmmword ptr [rdi + r8 + 16], xmm1
    movdqu  xmmword ptr [rdi + r8 + 32], xmm2
    movdqu  xmmword ptr [rdi + r8 + 48], xmm3
    add     r8, 64
    jmp     forward64
forward_tail:
    ; The last 64 bytes or fewer, from r8 on.
    add     rdi, r8
    add     rsi, r8
    mov     rdx, rax
    jmp     short_copy
forward_rep:
    mov     rcx, rdx
    rep     movsb
    jmp     done

    ; Backward: rdx counts the bytes not yet copied, all below it.
backward:
    ; Each loop is entered past its test, which it repeats at its foot, so that a step costs one branch.
    test    ecx, ecx
    jz      backward64
    cmp     rdx, 128
    jb      backward128_done
backward128:
    vmovdqu ymm0, ymmword ptr [rsi + rdx - 128]
    vmovdqu ymm1, ymmword ptr [rsi + rdx - 96]
    vmovdqu ymm2, ymmword ptr [rsi + rdx - 64]
    vmovdqu ymm3, ymmword ptr [rsi + rdx - 32]
    vmovdqu ymmword ptr [rdi + rdx - 128], ymm0
    vmovdqu ymmword ptr [rdi + rdx - 96], ymm1
    vmovdqu ymmword ptr [rdi + rdx - 64], ymm2
    vmovdqu ymmword ptr [rdi + rdx - 32], ymm3
    sub     rdx, 128
    cmp     rdx, 128
    jae     backward128
backward128_done:
    vzeroupper
backward64:
    cmp     rdx, 64
    jbe     short_copy
backward64_step:
    movdqu  xmm0, xmmword ptr [rsi + rdx - 64]
    movdqu  xmm1, xmmword ptr [rsi + rdx - 48]
    movdqu  xmm2, xmmword ptr [rsi + rdx - 32]
    movdqu  xmm3, xmmword ptr [rsi + rdx - 16]
    movdqu  xmmword ptr [rdi + rdx - 64], xmm0
    movdqu  xmmword ptr [rdi + rdx - 48], xmm1
    movdqu  xmmword ptr [rdi + rdx - 32], xmm2
    movdqu  xmmword ptr [rdi + rdx - 16], xmm3
    sub     rdx, 64
    cmp     rdx, 64
    ja      backward64_step

    ; At most 64 bytes, every one loaded before any is stored.
short_copy:
    cmp     rdx, 32
    jb      short16
    movdqu  xmm0, xmmword ptr [rsi]
    movdqu  xmm1, xmmword ptr [rsi + 16]
    movdqu  xmm2, xmmword ptr [rsi + rdx - 32]
    movdqu  xmm3, xmmword ptr [rsi + rdx - 16]
    movdqu  xmmword ptr [rdi], xmm0
    movdqu  xmmword ptr [rdi + 16], xmm1
    movdqu  xmmword ptr [rdi + rdx - 32], xmm2
    movdqu  xmmword ptr [rdi + rdx - 16], xmm3
    jmp     done
short16:
    cmp     rdx, 16
    jb      short8
    movdqu  xmm0, xmmword ptr [rsi]
    movdqu  xmm1, xmmword ptr [rsi + rdx - 16]
    movdqu  xmmword ptr [rdi], xmm0
    movdqu  xmmword ptr [rdi + rdx - 16], xmm1
    jmp     done
short8:
    cmp     rdx, 8
    jb      short4
    mov     rax, qword ptr [rsi]
    mov     rcx, qword ptr [rsi + rdx - 8]
    mov     qword ptr [rdi], rax
    mov     qword ptr [rdi + rdx - 8], rcx
    jmp     done
short4:
    cmp     rdx, 4
    jb      short2
    mov     eax, dword ptr [rsi]
    mov     ecx, dword ptr [rsi + rdx - 4]
    mov     dword ptr [rdi], eax
    mov     dword ptr [rdi + rdx - 4], ecx
    jmp     done
short2:
    cmp     rdx, 2
    jb      short1
    movzx   eax, word ptr [rsi]
    movzx   ecx, word ptr [rsi + rdx - 2]
    mov     word ptr [rdi], ax
    mov     word ptr [rdi + rdx - 2], cx
    jmp     done
short1:
    test    rdx, rdx
    jz      done
    movzx   eax, byte ptr [rsi]
    mov     byte ptr [rdi], al
done:
    pop     rsi
    pop     rdi
    ret
isolineSharedCopyKernel ENDP

; AVX2 needs the CPU's AVX (CPUID.1:ECX.28) and OSXSAVE (ECX.27), the OS saving XMM and YMM state (XCR0 bits 1
; and 2), and the CPU's AVX2 (CPUID.(7,0):EBX.5). Leaf 7 exists only where leaf 0 reports a maximum of at least 7:
; above the maximum, a CPU answers with the data of its highest basic leaf.
ALIGN 16
isolineSharedCopyHostTier PROC FRAME
    push    rbx
    .pushreg rbx
    .endprolog
    xor     eax, eax
    cpuid
    cmp     eax, 7
    jb      baseline
    mov     eax, 1
    cpuid
    mov     r8d, ecx
    and     r8d, 18000000h
    cmp     r8d, 18000000h
    jne     baseline
    xor     ecx, ecx
    xgetbv
    and     eax, 6
    cmp     eax, 6
    jne     baseline
    mov     eax, 7
    xor     ecx, ecx
    cpuid
    test    ebx, 20h
    jz      baseline
    mov     eax, 1
    pop     rbx
    ret
baseline:
    xor     eax, eax
    pop     rbx
    ret
isolineSharedCopyHostTier ENDP

END
