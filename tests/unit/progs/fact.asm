; eax = fact(10), recursive stdcall with a stack frame
    push 10
    call fact
    int3
fact:
    push ebp
    mov ebp, esp
    mov ecx, [ebp + 8]
    cmp ecx, 1
    jbe .one
    lea edx, [ecx - 1]
    push ecx
    push edx
    call fact
    pop ecx
    imul eax, ecx
    jmp .out
.one:
    mov eax, 1
.out:
    leave
    ret 4
