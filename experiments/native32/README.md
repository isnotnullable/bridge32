# Experiment: 32-bit code run natively in a 64-bit process

Not part of the library and not meant for `main`. It asks one question: can a native 64-bit process run 32-bit x86 code by far-calling the 32-bit code segment (selector `0x23`), and what does each crossing cost?

`native32.c` copies small thunks and 32-bit snippets below 4 GiB and runs one mode per process: `basic`, `time`, `long`, `callback`, `cbtime`, `threads`, and on Windows `fault`. `stubs.h` holds the bytes of `stubs.S`, assembled with `gcc -c stubs.S` and copied out with `objcopy -O binary`.

The workflow `.github/workflows/native32-experiment.yml` runs it on Windows and Linux runners when this branch is pushed.
