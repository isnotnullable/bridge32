; fnstenv after one push, then fnsave / frstor of a two-register stack
    fld1
    fnstenv [0x500100]
    fldz
    fnsave [0x500200]           ; also reinitialises the unit
    fld1                        ; overwritten by frstor
    frstor [0x500200]
    fstp qword [0x500300]       ; 0.0
    fstp qword [0x500308]       ; 1.0
    fld1
    fxsave [0x500400]
    int3
