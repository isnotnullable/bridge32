/*
 * Box2D 3 calls two 64-bit intrinsics that 32-bit MSVC has only as
 * functions it does not supply: _InterlockedExchangeAdd64 and __popcnt64.
 * These stand in for them in rc_box2d.dll. The population count is done
 * without the popcnt instruction, which the CPU bridge32 reports lacks.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
__int64 _InterlockedCompareExchange64(__int64 volatile *dst, __int64 value, __int64 comparand);
#pragma intrinsic(_InterlockedCompareExchange64)

__int64 _InterlockedExchangeAdd64(__int64 volatile *dst, __int64 value)
{
    __int64 old;
    do old = *dst;
    while (_InterlockedCompareExchange64(dst, old + value, old) != old);
    return old;
}

unsigned __int64 __popcnt64(unsigned __int64 x)
{
    x = x - ((x >> 1) & 0x5555555555555555ull);
    x = (x & 0x3333333333333333ull) + ((x >> 2) & 0x3333333333333333ull);
    x = (x + (x >> 4)) & 0x0f0f0f0f0f0f0f0full;
    return (x * 0x0101010101010101ull) >> 56;
}
