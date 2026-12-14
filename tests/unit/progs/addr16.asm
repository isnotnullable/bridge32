; 16-bit addressing with the 0x67 prefix
    a16 mov eax, [bx]
    a16 lea edx, [bx + si + 5]
    a16 mov ecx, [bp + di - 2]   ; bp-based: default segment SS
    int3
