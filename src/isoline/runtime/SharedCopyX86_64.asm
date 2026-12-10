; SPDX-License-Identifier: Apache-2.0
;
; The x86-64 kernel of sharedCopy() (runtime/SharedBulk.hpp, plan D5) for MASM (ml64, llvm-ml): memory.copy on
; a shared memory, as memmove does it. Machine code is outside the C++ object model, so a guest racing with it is
; no data race in Isoline's own code. runtime/SharedCopyX86_64.S is the same kernel in GNU syntax, and its
; comment describes the copy's shape; this one follows it step for step.
;
; One entry per tier, each void(std::byte* destination, std::byte const* source, uint64_t bytes):
; isolineSharedCopyEvex512, isolineSharedCopyEvex256, isolineSharedCopyAvx2 and isolineSharedCopySse2
; (runtime/SharedCopyX86_64Tiers.cpp).
;
; Win64: rcx, rdx, r8. rdi and rsi are callee-saved, so the SSE2 and AVX2 body's prologue saves them, with unwind
; data, and moves its arguments into rep movsb's places (rdi the destination, rsi the source, rdx the bytes, ecx
; the tier its entry put in r9d). It uses only xmm0 to xmm3 and ymm0 to ymm3, which Win64 leaves volatile. The
; AVX-512 bodies are leaves that keep the arguments where they arrive (rcx, rdx, r8), use rax, r9, r10, k1, and
; r0 to r3 and r16 to r20 of their width, all volatile, and so need no unwind data.

REP_MOVSB_BYTES EQU 65536
; Where an AVX-512 tier's forward copy hands over to rep movsb (SharedCopyX86_64.S says why).
EVEX_REP_MOVSB_BYTES EQU 67108864

; A code segment of its own, 64-byte aligned, so that ALIGN 32 and ALIGN 64 hold (.code's _TEXT is aligned to 16,
; and ml64 refuses a larger ALIGN in it); its section is .text$mn, as .code's, so the linker merges the two.
ISOLINE_TEXT SEGMENT ALIGN(64) EXECUTE READ ALIAS(".text$mn") 'CODE'

PUBLIC isolineSharedCopySse2
PUBLIC isolineSharedCopyAvx2
PUBLIC isolineSharedCopyEvex256
PUBLIC isolineSharedCopyEvex512
PUBLIC isolineSharedFillSse2
PUBLIC isolineSharedFillAvx2
PUBLIC isolineSharedFillEvex256
PUBLIC isolineSharedFillEvex512

; The SSE2 and AVX2 tiers' entries: the tier (0 or 1) in the fourth argument's register, then the body.
ALIGN 16
isolineSharedCopySse2 PROC
    xor     r9d, r9d
    jmp     isolineSharedCopySse2Avx2
isolineSharedCopySse2 ENDP

ALIGN 16
isolineSharedCopyAvx2 PROC
    mov     r9d, 1
    jmp     isolineSharedCopySse2Avx2
isolineSharedCopyAvx2 ENDP

ALIGN 16
isolineSharedCopySse2Avx2 PROC FRAME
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
isolineSharedCopySse2Avx2 ENDP

; An AVX-512 tier (runtime/SharedCopyX86_64.S describes its shape): entry, in vectors of vbytes bytes in the vreg
; registers (operand size vptr), whose opmask kmovop moves from kmask (rax, or its low half). The parameters avoid
; MASM's operators (WIDTH, MASK).
EVEX_COPY MACRO entry, vreg, vbytes, vptr, kmovop, kmask
    LOCAL upto4, four, longer, fwloop, fwdone, backward, bwloop, bwdone
ALIGN 32
entry PROC
    cmp     r8, vbytes
    ja      upto4
    ; Up to one vector: an opmask of the low bits of the length (bzhi keeps all 64 where it is 64).
    mov     rax, -1
    bzhi    rax, rax, r8
    kmovop  k1, kmask
    vmovdqu8 vreg&0{k1}{z}, vptr ptr [rdx]
    vmovdqu8 vptr ptr [rcx]{k1}, vreg&0
    vzeroupper
    ret
upto4:
    cmp     r8, 4 * vbytes
    ja      longer
    cmp     r8, 2 * vbytes
    ja      four
    ; Up to two vectors: the first and the last, overlapping.
    vmovdqu64 vreg&0, vptr ptr [rdx]
    vmovdqu64 vreg&1, vptr ptr [rdx + r8 - vbytes]
    vmovdqu64 vptr ptr [rcx], vreg&0
    vmovdqu64 vptr ptr [rcx + r8 - vbytes], vreg&1
    vzeroupper
    ret
four:
    ; Up to four vectors: the first two and the last two, overlapping.
    vmovdqu64 vreg&0, vptr ptr [rdx]
    vmovdqu64 vreg&1, vptr ptr [rdx + vbytes]
    vmovdqu64 vreg&2, vptr ptr [rdx + r8 - 2 * vbytes]
    vmovdqu64 vreg&3, vptr ptr [rdx + r8 - vbytes]
    vmovdqu64 vptr ptr [rcx], vreg&0
    vmovdqu64 vptr ptr [rcx + vbytes], vreg&1
    vmovdqu64 vptr ptr [rcx + r8 - 2 * vbytes], vreg&2
    vmovdqu64 vptr ptr [rcx + r8 - vbytes], vreg&3
    vzeroupper
    ret
longer:
    ; Backward when the destination lies above the source within the bytes copied.
    mov     rax, rcx
    sub     rax, rdx
    cmp     rax, r8
    jb      backward
    ; Forward: the first vector and the last four first, then aligned four-vector steps from r9 up.
    cmp     r8, EVEX_REP_MOVSB_BYTES
    jae     isolineSharedCopySse2
    vmovdqu64 vreg&16, vptr ptr [rdx]
    vmovdqu64 vreg&17, vptr ptr [rdx + r8 - vbytes]
    vmovdqu64 vreg&18, vptr ptr [rdx + r8 - 2 * vbytes]
    vmovdqu64 vreg&19, vptr ptr [rdx + r8 - 3 * vbytes]
    vmovdqu64 vreg&20, vptr ptr [rdx + r8 - 4 * vbytes]
    mov     r9, rcx
    and     r9, vbytes - 1
    neg     r9
    add     r9, vbytes
    lea     r10, [r8 - 4 * vbytes]
    cmp     r9, r10
    jae     fwdone
    ALIGN 64
fwloop:
    vmovdqu64 vreg&0, vptr ptr [rdx + r9]
    vmovdqu64 vreg&1, vptr ptr [rdx + r9 + vbytes]
    vmovdqu64 vreg&2, vptr ptr [rdx + r9 + 2 * vbytes]
    vmovdqu64 vreg&3, vptr ptr [rdx + r9 + 3 * vbytes]
    vmovdqa64 vptr ptr [rcx + r9], vreg&0
    vmovdqa64 vptr ptr [rcx + r9 + vbytes], vreg&1
    vmovdqa64 vptr ptr [rcx + r9 + 2 * vbytes], vreg&2
    vmovdqa64 vptr ptr [rcx + r9 + 3 * vbytes], vreg&3
    add     r9, 4 * vbytes
    cmp     r9, r10
    jb      fwloop
fwdone:
    vmovdqu64 vptr ptr [rcx + r8 - vbytes], vreg&17
    vmovdqu64 vptr ptr [rcx + r8 - 2 * vbytes], vreg&18
    vmovdqu64 vptr ptr [rcx + r8 - 3 * vbytes], vreg&19
    vmovdqu64 vptr ptr [rcx + r8 - 4 * vbytes], vreg&20
    vmovdqu64 vptr ptr [rcx], vreg&16
    vzeroupper
    ret
backward:
    ; Backward: the last vector and the first four first, then aligned four-vector steps ending at r9, down.
    vmovdqu64 vreg&16, vptr ptr [rdx + r8 - vbytes]
    vmovdqu64 vreg&17, vptr ptr [rdx]
    vmovdqu64 vreg&18, vptr ptr [rdx + vbytes]
    vmovdqu64 vreg&19, vptr ptr [rdx + 2 * vbytes]
    vmovdqu64 vreg&20, vptr ptr [rdx + 3 * vbytes]
    lea     r9, [rcx + r8]
    and     r9, vbytes - 1
    neg     r9
    add     r9, r8
    cmp     r9, 4 * vbytes
    jbe     bwdone
    ALIGN 64
bwloop:
    vmovdqu64 vreg&0, vptr ptr [rdx + r9 - 4 * vbytes]
    vmovdqu64 vreg&1, vptr ptr [rdx + r9 - 3 * vbytes]
    vmovdqu64 vreg&2, vptr ptr [rdx + r9 - 2 * vbytes]
    vmovdqu64 vreg&3, vptr ptr [rdx + r9 - vbytes]
    vmovdqa64 vptr ptr [rcx + r9 - 4 * vbytes], vreg&0
    vmovdqa64 vptr ptr [rcx + r9 - 3 * vbytes], vreg&1
    vmovdqa64 vptr ptr [rcx + r9 - 2 * vbytes], vreg&2
    vmovdqa64 vptr ptr [rcx + r9 - vbytes], vreg&3
    sub     r9, 4 * vbytes
    cmp     r9, 4 * vbytes
    ja      bwloop
bwdone:
    vmovdqu64 vptr ptr [rcx], vreg&17
    vmovdqu64 vptr ptr [rcx + vbytes], vreg&18
    vmovdqu64 vptr ptr [rcx + 2 * vbytes], vreg&19
    vmovdqu64 vptr ptr [rcx + 3 * vbytes], vreg&20
    vmovdqu64 vptr ptr [rcx + r8 - vbytes], vreg&16
    vzeroupper
    ret
entry ENDP
ENDM

EVEX_COPY isolineSharedCopyEvex512, zmm, 64, zmmword, kmovq, rax
EVEX_COPY isolineSharedCopyEvex256, ymm, 32, ymmword, kmovd, eax

; A fill tier (runtime/SharedCopyX86_64.S describes its shape): entry sets r8 bytes from rcx to the low byte of
; edx, in vectors of vbytes bytes in the vreg registers (operand size vptr), stored by storeu (any address) and
; storea (an aligned one). kind is sse2, avx2 or evex: how the byte is broadcast, how a fill of one vector or less
; is stored (scalar halves, or one opmask store whose mask kmovop moves from kmask), and whether the exits run
; vzeroupper. A leaf on rax, r9, r10, k1 and vreg0, all volatile.
FILL MACRO entry, kind, vreg, vbytes, vptr, storeu, storea, kmovop, kmask
    LOCAL upto4, four, longer, steps, last4, done, halves8, halves4, halves2, single, scalardone, below16
ALIGN 32
entry PROC
IFIDN <kind>, <evex>
    vpbroadcastb vreg&0, edx
ELSE
    movzx   eax, dl
    imul    eax, eax, 01010101h
    movd    xmm0, eax
    pshufd  xmm0, xmm0, 0
IFIDN <kind>, <avx2>
    vpbroadcastd ymm0, xmm0
ENDIF
ENDIF
    cmp     r8, vbytes
    ja      upto4
IFIDN <kind>, <evex>
    ; Up to one vector: one store under an opmask of the low bits of the length.
    mov     rax, -1
    bzhi    rax, rax, r8
    kmovop  k1, kmask
    vmovdqu8 vptr ptr [rcx]{k1}, vreg&0
    vzeroupper
    ret
ELSE
    ; Up to one vector: two overlapping halves of the largest power of two that fits.
    mov     r9d, eax
    shl     rax, 32
    or      rax, r9
IFIDN <kind>, <avx2>
    cmp     r8, 16
    jb      below16
    vmovdqu xmmword ptr [rcx], xmm0
    vmovdqu xmmword ptr [rcx + r8 - 16], xmm0
    vzeroupper
    ret
below16:
ENDIF
    cmp     r8, 8
    jb      halves4
    mov     qword ptr [rcx], rax
    mov     qword ptr [rcx + r8 - 8], rax
    jmp     scalardone
halves4:
    cmp     r8, 4
    jb      halves2
    mov     dword ptr [rcx], eax
    mov     dword ptr [rcx + r8 - 4], eax
    jmp     scalardone
halves2:
    cmp     r8, 2
    jb      single
    mov     word ptr [rcx], ax
    mov     word ptr [rcx + r8 - 2], ax
    jmp     scalardone
single:
    test    r8, r8
    jz      scalardone
    mov     byte ptr [rcx], al
scalardone:
IFIDN <kind>, <avx2>
    vzeroupper
ENDIF
    ret
ENDIF
upto4:
    cmp     r8, 4 * vbytes
    ja      longer
    cmp     r8, 2 * vbytes
    ja      four
    ; Up to two vectors: the first and the last, overlapping.
    storeu  vptr ptr [rcx], vreg&0
    storeu  vptr ptr [rcx + r8 - vbytes], vreg&0
    jmp     done
four:
    ; Up to four vectors: the first two and the last two, overlapping.
    storeu  vptr ptr [rcx], vreg&0
    storeu  vptr ptr [rcx + vbytes], vreg&0
    storeu  vptr ptr [rcx + r8 - 2 * vbytes], vreg&0
    storeu  vptr ptr [rcx + r8 - vbytes], vreg&0
    jmp     done
longer:
    ; Longer: the first vector, aligned four-vector steps from r9 on, then the last four.
    storeu  vptr ptr [rcx], vreg&0
    mov     r9, rcx
    and     r9, vbytes - 1
    neg     r9
    add     r9, vbytes
    lea     r10, [r8 - 4 * vbytes]
    cmp     r9, r10
    jae     last4
    ALIGN 64
steps:
    storea  vptr ptr [rcx + r9], vreg&0
    storea  vptr ptr [rcx + r9 + vbytes], vreg&0
    storea  vptr ptr [rcx + r9 + 2 * vbytes], vreg&0
    storea  vptr ptr [rcx + r9 + 3 * vbytes], vreg&0
    add     r9, 4 * vbytes
    cmp     r9, r10
    jb      steps
last4:
    storeu  vptr ptr [rcx + r8 - 4 * vbytes], vreg&0
    storeu  vptr ptr [rcx + r8 - 3 * vbytes], vreg&0
    storeu  vptr ptr [rcx + r8 - 2 * vbytes], vreg&0
    storeu  vptr ptr [rcx + r8 - vbytes], vreg&0
done:
IFDIF <kind>, <sse2>
    vzeroupper
ENDIF
    ret
entry ENDP
ENDM

FILL isolineSharedFillSse2, sse2, xmm, 16, xmmword, movdqu, movdqa, kmovd, eax
FILL isolineSharedFillAvx2, avx2, ymm, 32, ymmword, vmovdqu, vmovdqa, kmovd, eax
FILL isolineSharedFillEvex256, evex, ymm, 32, ymmword, vmovdqu64, vmovdqa64, kmovd, eax
FILL isolineSharedFillEvex512, evex, zmm, 64, zmmword, vmovdqu64, vmovdqa64, kmovq, rax

ISOLINE_TEXT ENDS

END
