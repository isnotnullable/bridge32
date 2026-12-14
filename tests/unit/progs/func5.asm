; called by the host with a sentinel return address
    mov eax, [esp + 4]
    add eax, [esp + 8]
    ret
