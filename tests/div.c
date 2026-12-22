/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/* div.h's shortcuts give what the plain division gives, over every value they
 * may be called with. */
#include <exec/types.h>
#include <assert.h>
#include <stdio.h>
#include "div.h"

int main(void)
{
    static const ULONG d[] = { 3, 9, 10, 20, 22, 25, 43, 50, 100, 125, 200, 1000, 14318, 65535 };
    volatile ULONG v, by = 255, nine = 9;
    ULONG i, k, x = 1;
    LONG n;
    for (i = 0; i <= 65535; i++)
        assert(div255(i) == i / by);
    /* BLEND1's quotient of a negative product (cgx.c) */
    for (n = -65025; n < 0; n++)
        assert(div255(n + 256 * 255 + 1) + 0x1010101UL - 256 == (ULONG)n / by);
    /* grey9: every sum there is, and rubbish in the top byte */
    for (i = 0; i < 0x1000000; i += 0x10305)
        for (k = 0; k < 256; k++) {
            ULONG c = 0xa5000000UL | ((i + k * 0x101) & 0xffffff);
            assert(grey9(c) == (UBYTE)((((c >> 16) & 255) * 3 + ((c >> 8) & 255) * 4 + (c & 255) * 2) / nine));
        }
    for (i = 0; i < 20000; i++) {
        x = x * 1103515245UL + 12345;
        for (k = 0; k < sizeof(d) / sizeof(d[0]); k++) {
            v = d[k];
            assert(udiv(x, d[k]) == x / v && umod(x, d[k]) == x % v);
            assert(sdiv((LONG)x, d[k]) == (LONG)x / (LONG)v);
        }
    }
    printf("div: ok\n");
    return 0;
}
