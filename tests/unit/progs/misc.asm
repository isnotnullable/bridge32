; push esp / pop esp / cpuid / xchg / pushf-popf round trip
    mov edi, esp
    push esp
    pop esi                   ; esi = old esp
    xor eax, eax
    cpuid                     ; ebx:edx:ecx = vendor
    mov [0x500000], ebx
    mov [0x500004], edx
    mov [0x500008], ecx
    mov eax, 1
    cpuid
    mov ebp, edx              ; feature bits
    pushfd
    or dword [esp], 0x200000  ; toggle ID: CPUID present check
    popfd
    pushfd
    pop eax
    int3
