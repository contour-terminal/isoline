; SPDX-License-Identifier: Apache-2.0
;
; The fiber tests' probes on Windows x64, for MASM (ml64, llvm-ml) (CalleeSavedProbe.hpp). Test support.
;
;     void isolineProbeCalleeSaved(uint64_t const* pattern, uint64_t* observed, void (*callback)(void*),
;                                  void* context);
;     uint64_t isolineReadShadowStackPointer();
;
; Win64 keeps rbx, rbp, rdi, rsi, r12 to r15 and xmm6 to xmm15 across a call: slots 0 to 7 are the general
; registers in that order, slots 8 to 17 the low halves of xmm6 to xmm15. The arguments arrive in rcx, rdx, r8 and
; r9. The probe saves every one of them with unwind data, loads the pattern, calls the callback with the 32 bytes
; of home space Win64 gives a callee, stores what the registers hold after it, and restores them.
;
; The frame below the eight pushes (rsp is 8 above a multiple of 16 after them): the home space at 0, xmm6 to
; xmm15 at 32 to 176 (16-aligned), observed at 192; 200 bytes, so that rsp is 16-aligned at the call.

FRAME_BYTES EQU 200
XMM_SAVES EQU 32
OBSERVED_SAVE EQU 192

PUBLIC isolineProbeCalleeSaved
PUBLIC isolineReadShadowStackPointer

.code

ALIGN 16
isolineProbeCalleeSaved PROC FRAME
    push    rbx
    .pushreg rbx
    push    rbp
    .pushreg rbp
    push    rdi
    .pushreg rdi
    push    rsi
    .pushreg rsi
    push    r12
    .pushreg r12
    push    r13
    .pushreg r13
    push    r14
    .pushreg r14
    push    r15
    .pushreg r15
    sub     rsp, FRAME_BYTES
    .allocstack FRAME_BYTES
    movaps  XMMWORD PTR [rsp + XMM_SAVES + 0], xmm6
    .savexmm128 xmm6, XMM_SAVES + 0
    movaps  XMMWORD PTR [rsp + XMM_SAVES + 16], xmm7
    .savexmm128 xmm7, XMM_SAVES + 16
    movaps  XMMWORD PTR [rsp + XMM_SAVES + 32], xmm8
    .savexmm128 xmm8, XMM_SAVES + 32
    movaps  XMMWORD PTR [rsp + XMM_SAVES + 48], xmm9
    .savexmm128 xmm9, XMM_SAVES + 48
    movaps  XMMWORD PTR [rsp + XMM_SAVES + 64], xmm10
    .savexmm128 xmm10, XMM_SAVES + 64
    movaps  XMMWORD PTR [rsp + XMM_SAVES + 80], xmm11
    .savexmm128 xmm11, XMM_SAVES + 80
    movaps  XMMWORD PTR [rsp + XMM_SAVES + 96], xmm12
    .savexmm128 xmm12, XMM_SAVES + 96
    movaps  XMMWORD PTR [rsp + XMM_SAVES + 112], xmm13
    .savexmm128 xmm13, XMM_SAVES + 112
    movaps  XMMWORD PTR [rsp + XMM_SAVES + 128], xmm14
    .savexmm128 xmm14, XMM_SAVES + 128
    movaps  XMMWORD PTR [rsp + XMM_SAVES + 144], xmm15
    .savexmm128 xmm15, XMM_SAVES + 144
    .endprolog
    mov     QWORD PTR [rsp + OBSERVED_SAVE], rdx
    mov     r10, rcx
    mov     rax, r8
    mov     rcx, r9
    mov     rbx, QWORD PTR [r10 + 0]
    mov     rbp, QWORD PTR [r10 + 8]
    mov     rdi, QWORD PTR [r10 + 16]
    mov     rsi, QWORD PTR [r10 + 24]
    mov     r12, QWORD PTR [r10 + 32]
    mov     r13, QWORD PTR [r10 + 40]
    mov     r14, QWORD PTR [r10 + 48]
    mov     r15, QWORD PTR [r10 + 56]
    movq    xmm6, QWORD PTR [r10 + 64]
    movq    xmm7, QWORD PTR [r10 + 72]
    movq    xmm8, QWORD PTR [r10 + 80]
    movq    xmm9, QWORD PTR [r10 + 88]
    movq    xmm10, QWORD PTR [r10 + 96]
    movq    xmm11, QWORD PTR [r10 + 104]
    movq    xmm12, QWORD PTR [r10 + 112]
    movq    xmm13, QWORD PTR [r10 + 120]
    movq    xmm14, QWORD PTR [r10 + 128]
    movq    xmm15, QWORD PTR [r10 + 136]
    call    rax
    mov     r10, QWORD PTR [rsp + OBSERVED_SAVE]
    mov     QWORD PTR [r10 + 0], rbx
    mov     QWORD PTR [r10 + 8], rbp
    mov     QWORD PTR [r10 + 16], rdi
    mov     QWORD PTR [r10 + 24], rsi
    mov     QWORD PTR [r10 + 32], r12
    mov     QWORD PTR [r10 + 40], r13
    mov     QWORD PTR [r10 + 48], r14
    mov     QWORD PTR [r10 + 56], r15
    movq    QWORD PTR [r10 + 64], xmm6
    movq    QWORD PTR [r10 + 72], xmm7
    movq    QWORD PTR [r10 + 80], xmm8
    movq    QWORD PTR [r10 + 88], xmm9
    movq    QWORD PTR [r10 + 96], xmm10
    movq    QWORD PTR [r10 + 104], xmm11
    movq    QWORD PTR [r10 + 112], xmm12
    movq    QWORD PTR [r10 + 120], xmm13
    movq    QWORD PTR [r10 + 128], xmm14
    movq    QWORD PTR [r10 + 136], xmm15
    movaps  xmm6, XMMWORD PTR [rsp + XMM_SAVES + 0]
    movaps  xmm7, XMMWORD PTR [rsp + XMM_SAVES + 16]
    movaps  xmm8, XMMWORD PTR [rsp + XMM_SAVES + 32]
    movaps  xmm9, XMMWORD PTR [rsp + XMM_SAVES + 48]
    movaps  xmm10, XMMWORD PTR [rsp + XMM_SAVES + 64]
    movaps  xmm11, XMMWORD PTR [rsp + XMM_SAVES + 80]
    movaps  xmm12, XMMWORD PTR [rsp + XMM_SAVES + 96]
    movaps  xmm13, XMMWORD PTR [rsp + XMM_SAVES + 112]
    movaps  xmm14, XMMWORD PTR [rsp + XMM_SAVES + 128]
    movaps  xmm15, XMMWORD PTR [rsp + XMM_SAVES + 144]
    add     rsp, FRAME_BYTES
    pop     r15
    pop     r14
    pop     r13
    pop     r12
    pop     rsi
    pop     rdi
    pop     rbp
    pop     rbx
    ret
isolineProbeCalleeSaved ENDP

; The shadow-stack pointer: rdsspq, which leaves its register alone where the thread runs on no shadow stack (CET
; off), so that rax stays 0. Spelled as bytes, F3 48 0F 1E C8 (rdsspq rax), since not every MASM knows it.
ALIGN 16
isolineReadShadowStackPointer PROC
    xor     eax, eax
    DB      0F3h, 048h, 00Fh, 01Eh, 0C8h
    ret
isolineReadShadowStackPointer ENDP

END
