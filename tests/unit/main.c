/*
 * Unit test driver. Usage: b32_unit [NAME-SUBSTRING]
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "b32test.h"

#include <string.h>

int b32t_failed;
long b32t_checks;

extern const b32t_case b32t_mem[];
extern const b32t_case b32t_flags[];
extern const b32t_case b32t_int[];
extern const b32t_case b32t_cpu[];
extern const b32t_case b32t_hle[];
extern const b32t_case b32t_loader[];
extern const b32t_case b32t_fpu[];
extern const b32t_case b32t_bridge[];
extern const b32t_case b32t_win32[];
extern const b32t_case b32t_api[];

int main(int argc, char **argv)
{
    const b32t_case *suites[] = { b32t_mem, b32t_flags, b32t_int, b32t_cpu, b32t_hle, b32t_loader, b32t_fpu, b32t_bridge, b32t_win32, b32t_api };
    const char *filter = argc > 1 ? argv[1] : NULL;
    int run = 0, failed = 0;
    unsigned s;
    /* unbuffered, so a hang or crash still shows which test was running */
    setvbuf(stdout, NULL, _IONBF, 0);
    for (s = 0; s < sizeof suites / sizeof suites[0]; s++) {
        const b32t_case *t;
        for (t = suites[s]; t->name; t++) {
            if (filter && !strstr(t->name, filter)) continue;
            b32t_failed = 0;
            printf("run  %s\n", t->name);
            t->fn();
            run++;
            if (b32t_failed) { failed++; printf("FAIL %s\n", t->name); }
            else printf("ok   %s\n", t->name);
        }
    }
    printf("%d tests, %d failed, %ld checks\n", run, failed, b32t_checks);
    return failed ? 1 : 0;
}
