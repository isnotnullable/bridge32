; an unmasked zero divide is reported at the next waiting x87 instruction
    fldcw [0x500000]            ; 0x037B: zero divide unmasked
    fld1
    fldz
    fdivp st1, st0
    mov eax, 1                  ; integer code still runs
    fwait
    int3
