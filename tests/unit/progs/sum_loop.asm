; eax = 1 + 2 + ... + 100 with loop
    mov ecx, 100
    xor eax, eax
.l: add eax, ecx
    loop .l
    int3
