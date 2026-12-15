; an unmasked SSE divide by zero stops before the result is written, and
; a misaligned movaps is a #GP
    ldmxcsr [0x500000]           ; 0x1D80: zero divide unmasked
    movss xmm0, [0x500010]       ; 1.0
    xorps xmm1, xmm1
    divss xmm0, xmm1
    int3
