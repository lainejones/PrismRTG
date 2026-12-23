/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/* Divisions by a constant that every 68020 to 68060 does in hardware.
 *
 * gcc turns x / 100 into a MULU.L with a 64-bit product, with -m68020-60 too.
 * A 68060 has no such instruction: 68060.library emulates it, slowly, and
 * before that library is loaded it crashes. tests/check060.sh looks for them
 * in the finished programs. */
#ifndef PRISM_DIV_H
#define PRISM_DIV_H
#include <exec/types.h>

/* a / b and a % b by DIVU.L with a 32-bit dividend: for code that runs now and
 * then. The empty asm hides that b is a constant. */
static inline ULONG udiv(ULONG a, ULONG b)
{
    __asm("" : "+d"(b));
    return a / b;
}
static inline LONG sdiv(LONG a, LONG b)
{
    __asm("" : "+d"(b));
    return a / b;
}
static inline ULONG umod(ULONG a, ULONG b)
{
    __asm("" : "+d"(b));
    return a % b;
}

/* x / 255 for every UWORD: one MULU.W */
static inline ULONG div255(UWORD x)
{
    UWORD k = 0x8081;
    __asm("" : "+d"(k));                 /* else gcc makes a MULU.L of it */
    return ((ULONG)x * k) >> 23;
}

/* one colour channel, c over d with alpha a, na = 255 - a: (d * na + c * a) / 255
 * to the nearest. (v + (v >> 8)) >> 8 is that for every v = sum + 128 there is. */
static inline UWORD blend1(UWORD d, UWORD c, UWORD na, UWORD a)
{
    UWORD v = (UWORD)((ULONG)d * na) + (UWORD)((ULONG)c * a) + 128;
    return (UWORD)(v + (v >> 8)) >> 8;
}

/* the brightness 0-255 of a colour, (3 red + 4 green + 2 blue) / 9: the sum is
 * 2295 at most, and x * 7282 >> 16 is x / 9 up to 32767 */
static inline UBYTE grey9(ULONG rgb)
{
    UWORD s = (UWORD)((UBYTE)(rgb >> 16) * 3 + (UBYTE)(rgb >> 8) * 4 + (UBYTE)rgb * 2);
    return ((ULONG)s * (UWORD)7282) >> 16;
}
#endif
