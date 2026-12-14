; 1.5 + 2.25, the square root of 2.25, and 3.75 rounded to an integer
    fld qword [0x500000]        ; 1.5
    fadd qword [0x500008]       ; + 2.25
    fst qword [0x500010]        ; 3.75
    fistp dword [0x500018]      ; 4 (round to nearest even)
    fld qword [0x500008]
    fsqrt
    fstp qword [0x500020]       ; 1.5
    int3
