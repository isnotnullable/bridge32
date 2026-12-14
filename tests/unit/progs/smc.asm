; the guest patches code it has already run
    call target
    mov ebx, eax
    mov byte [target + 1], 42
    call target
    int3
target:
    mov eax, 7
    ret
