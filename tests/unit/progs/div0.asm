    mov eax, 1234
    xor ecx, ecx
    xor edx, edx
    div ecx                   ; #DE here
    int3
