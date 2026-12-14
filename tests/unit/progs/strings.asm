; big forward copy, overlapping replicate copy, backward copy, fills
    cld
    mov esi, 0x500000
    mov edi, 0x600000
    mov ecx, 1000
    rep movsd                 ; 4000 bytes, fast path
    mov esi, 0x700000
    lea edi, [esi + 1]
    mov ecx, 99
    rep movsb                 ; overlapping: replicates byte 0
    std
    mov esi, 0x5000FF
    mov edi, 0x6100FF
    mov ecx, 256
    rep movsb                 ; backwards
    cld
    mov edi, 0x620000
    mov al, 0x5A
    mov ecx, 5000
    rep stosb
    mov edi, 0x630000
    mov eax, 0x11223344
    mov ecx, 100
    rep stosd
    mov edi, 0x620000
    mov ecx, 5000
    mov al, 0x5A
    repe scasb                ; all match: ecx ends 0, ZF=1
    int3
