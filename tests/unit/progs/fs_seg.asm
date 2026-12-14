; fs-relative loads as Windows code does for the TEB
    mov eax, [fs:0x18]
    mov ebx, [fs:0]
    mov esi, 4
    fs mov ecx, [esi]          ; fs override with a register base
    mov dword [fs:8], 0xCAFEBABE
    int3
