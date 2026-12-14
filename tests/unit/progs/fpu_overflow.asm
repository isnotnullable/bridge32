; nine pushes overflow the eight-register stack
    fld1
    fld1
    fld1
    fld1
    fld1
    fld1
    fld1
    fld1
    fld1
    fnstsw ax
    fstp tword [0x500000]
    int3
