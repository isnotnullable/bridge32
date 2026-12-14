    mov eax, 0x55
    mov [0x900000], eax        ; unmapped: page fault, write
    mov ebx, [0x900000]
    int3
