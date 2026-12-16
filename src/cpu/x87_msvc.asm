; The host x87 primitives ops_fpu.c uses on MSVC x64 hosts, which have no
; inline assembly. Microsoft x64 calling convention: rcx, rdx, r8, r9, then
; the stack above the 32-byte home area.
;
; SPDX-License-Identifier: MIT
; Copyright (c) 2026 isnotnullable

.code

; unsigned b32_x87_fnstcw(void)
b32_x87_fnstcw PROC
    fnstcw  word ptr [rsp+8]
    movzx   eax, word ptr [rsp+8]
    ret
b32_x87_fnstcw ENDP

; void b32_x87_fldcw(unsigned cw)
b32_x87_fldcw PROC
    mov     word ptr [rsp+8], cx
    fldcw   word ptr [rsp+8]
    ret
b32_x87_fldcw ENDP

; unsigned b32_x87_fnstsw(void)
b32_x87_fnstsw PROC
    fnstsw  ax
    movzx   eax, ax
    ret
b32_x87_fnstsw ENDP

; void b32_x87_fnclex(void)
b32_x87_fnclex PROC
    fnclex
    ret
b32_x87_fnclex ENDP

; void b32_x87_op(unsigned op, const void *a, const void *b, void *r, uint16_t *sw)
; op: 0 add, 1 mul, 4 sub (a - b), 5 subr (b - a), 6 div (a / b), 7 divr (b / a)
b32_x87_op PROC
    fld     tbyte ptr [r8]          ; st1 = b
    fld     tbyte ptr [rdx]         ; st0 = a
    mov     rax, [rsp+40]           ; sw
    cmp     ecx, 0
    je      op_add
    cmp     ecx, 1
    je      op_mul
    cmp     ecx, 4
    je      op_sub
    cmp     ecx, 5
    je      op_subr
    cmp     ecx, 6
    je      op_div
    fdivr   st(0), st(1)
    jmp     done
op_add:
    fadd    st(0), st(1)
    jmp     done
op_mul:
    fmul    st(0), st(1)
    jmp     done
op_sub:
    fsub    st(0), st(1)
    jmp     done
op_subr:
    fsubr   st(0), st(1)
    jmp     done
op_div:
    fdiv    st(0), st(1)
done:
    fnstsw  word ptr [rax]
    fstp    tbyte ptr [r9]
    fstp    st(0)
    ret
b32_x87_op ENDP

; void b32_x87_trans(unsigned op, const void *a, const void *b, void *r0, void *r1, uint16_t *sw)
; a is st0 and b st1. op: 0 fsin, 1 fcos, 2 fsincos (r0 = sin, r1 = cos),
; 3 fptan (r0 = tan, r1 = 1), 4 fpatan, 5 fyl2x, 6 fyl2xp1, 7 f2xm1.
; The caller keeps sin, cos and tan to operands in range (no C2).
b32_x87_trans PROC
    mov     rax, [rsp+48]           ; sw
    mov     r10, [rsp+40]           ; r1
    cmp     ecx, 4
    jb      unary
    cmp     ecx, 7
    je      unary
    fld     tbyte ptr [r8]          ; st1 = b
    fld     tbyte ptr [rdx]         ; st0 = a
    cmp     ecx, 4
    je      t_patan
    cmp     ecx, 5
    je      t_yl2x
    fyl2xp1
    jmp     one
t_patan:
    fpatan
    jmp     one
t_yl2x:
    fyl2x
    jmp     one
unary:
    fld     tbyte ptr [rdx]
    cmp     ecx, 0
    je      t_sin
    cmp     ecx, 1
    je      t_cos
    cmp     ecx, 2
    je      t_sincos
    cmp     ecx, 3
    je      t_ptan
    f2xm1
    jmp     one
t_sin:
    fsin
    jmp     one
t_cos:
    fcos
    jmp     one
t_sincos:
    fsincos
    jmp     two
t_ptan:
    fptan
two:
    fnstsw  word ptr [rax]
    fstp    tbyte ptr [r10]
    fstp    tbyte ptr [r9]
    ret
one:
    fnstsw  word ptr [rax]
    fstp    tbyte ptr [r9]
    ret
b32_x87_trans ENDP

END
