/*
 * Structured exceptions in a guest DLL (MSVC, static CRT).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include <windows.h>

static volatile int *volatile null_ptr;

/* an access violation caught by __except: 1 */
__declspec(dllexport) int __cdecl seh_av(void)
{
    __try {
        *null_ptr = 1;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return 1;
    }
    return 0;
}

/* integer division by zero: -1 */
__declspec(dllexport) int __cdecl seh_div(int a, int b)
{
    __try {
        return a / b;
    } __except (GetExceptionCode() == EXCEPTION_INT_DIVIDE_BY_ZERO ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return -1;
    }
}

/* RaiseException through a __finally and an inner handler that declines:
 * log gets 1 (inner filter), 2 (outer filter), 3 (finally, abnormal),
 * 4 (__except); returns the exception's first parameter */
static int log_at(int *log, int *n, int v) { log[(*n)++] = v; return v; }

__declspec(dllexport) int __cdecl seh_nested(int *log)
{
    int n = 0, result = 0;
    __try {
        __try {
            __try {
                ULONG_PTR arg = 77;
                RaiseException(0xE0000042, 0, 1, &arg);
            } __finally {
                log_at(log, &n, AbnormalTermination() ? 3 : 30);
            }
        } __except (log_at(log, &n, 1), EXCEPTION_CONTINUE_SEARCH) {
            result = -1;
        }
    } __except (log_at(log, &n, 2),
                result = (int)GetExceptionInformation()->ExceptionRecord->ExceptionInformation[0],
                GetExceptionCode() == 0xE0000042 ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        log_at(log, &n, 4);
    }
    return result;
}

/* a filter that continues execution after RaiseException: 5 (continuing
 * after a fault would retry the faulting instruction, as on Windows) */
static volatile int filter_calls;

static int count_and_continue(void)
{
    filter_calls++;
    return EXCEPTION_CONTINUE_EXECUTION;
}

__declspec(dllexport) int __cdecl seh_continue(void)
{
    int r = 0;
    filter_calls = 0;
    __try {
        RaiseException(0xE0000043, 0, 0, NULL);
        r = 4 + filter_calls;
    } __except (count_and_continue()) {
        r = -1;
    }
    return r;
}
