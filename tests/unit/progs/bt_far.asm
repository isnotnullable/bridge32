; bt/bts with a register bit offset far outside the operand
    mov ebx, 0x500100
    mov eax, -100             ; dword at ebx-16, bit 28
    bts [ebx], eax
    setc cl
    bt [ebx], eax
    setc ch
    mov eax, 1000             ; dword at ebx+124, bit 8
    btc [ebx], eax
    int3
