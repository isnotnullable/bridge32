        .text
        .code64
thunk:  push %rbx; push %r12; push %r13; push %r14; push %r15; push %rsi; push %rdi; push %rbp
        mov %rsp,%rbx
        movabs $0x1212121234343434,%r12
        movabs $0x5656565678787878,%r13
        movabs $0x9a9a9a9abcbcbcbc,%r14
        movabs $0xdededede0f0f0f0f,%r15
        mov %rcx,%rsp
        lcall *(%rdx)
        mov %rbx,%rsp
        movabs $0x1212121234343434,%rcx
        cmp %rcx,%r12
        jne 1f
        movabs $0x5656565678787878,%rcx
        cmp %rcx,%r13
        jne 1f
        movabs $0x9a9a9a9abcbcbcbc,%rcx
        cmp %rcx,%r14
        jne 1f
        movabs $0xdededede0f0f0f0f,%rcx
        cmp %rcx,%r15
        je 2f
1:      mov $0xbad0bad0,%eax
2:      pop %rbp; pop %rdi; pop %rsi; pop %r15; pop %r14; pop %r13; pop %r12; pop %rbx
        ret
thunk_end:
stub64: push %rbp
        mov %rsp,%rbp
        and $-16,%rsp
        sub $32,%rsp
        movabs $0x1122334455667788,%rax
        call *%rax
        mov %rbp,%rsp
        pop %rbp
        lret
stub64_end:
        .code32
c_basic: xor %eax,%eax; inc %eax; inc %eax; inc %eax; lret
c_basic_end:
c_long: xor %eax,%eax
        mov $0xffffffff,%ecx
1:      add %ecx,%eax
        dec %ecx
        jnz 1b
        lret
c_long_end:
c_fault: mov 0,%eax
        mov $0x11,%eax
        lret
c_fault_end:
c_recover: mov $0x77,%eax
        lret
c_recover_end:
c_cb:   lcall $0x33,$0xaabbccdd
        inc %eax
        lret
c_cb_end:
c_cbloop: mov $0x55667788,%edi
1:      lcall $0x33,$0xaabbccdd
        dec %edi
        jnz 1b
        lret
c_cbloop_end:
