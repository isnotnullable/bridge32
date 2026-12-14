; eax = fib(30), iterative, with cmp/jcc
    xor eax, eax
    mov edx, 1
    mov ecx, 30
.l: test ecx, ecx
    jz .done
    lea ebx, [eax + edx]
    mov eax, edx
    mov edx, ebx
    dec ecx
    jmp .l
.done:
    int3
