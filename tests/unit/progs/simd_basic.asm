; SSE/SSE2/MMX basics: packed single add, int -> double, an integer shuffle,
; MMX add and emms
    movups xmm0, [0x500000]      ; 1 2 3 4
    movups xmm1, [0x500010]      ; 10 20 30 40
    addps xmm0, xmm1
    movups [0x500100], xmm0      ; 11 22 33 44
    mov eax, -7
    cvtsi2sd xmm2, eax
    movsd [0x500110], xmm2       ; -7.0
    movdqu xmm3, [0x500020]
    pshufd xmm3, xmm3, 0x1B      ; reverse the dwords
    movdqu [0x500120], xmm3
    movq mm0, [0x500030]
    paddw mm0, [0x500038]
    movq [0x500130], mm0
    emms
    int3
