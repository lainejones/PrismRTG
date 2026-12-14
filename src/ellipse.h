/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * ellipse.h - the dots of graphics.library's DrawEllipse.
 *
 * The ROM's midpoint ellipse with its 64-bit error terms, as area.c's
 * a_ellipse_core draws it for an area outline (its full mode, not the
 * one-dot-per-row mode of the fill): x runs from a down to 0 while y runs
 * from 0 up to b, each quadrant point gives the four symmetric dots, the
 * axes only once. Every dot comes exactly once, so COMPLEMENT drawing
 * gives the ROM's result too.
 *
 * ellipse_walk calls dot(ctx, dx, dy) for each dot, relative to the
 * centre. It is always inlined, so a constant dot function is inlined with
 * it. A driver's ellipse operation (boardops.h) must draw these dots.
 */
#ifndef PRISM_ELLIPSE_H
#define PRISM_ELLIPSE_H
#include <exec/types.h>

typedef void (*ellipse_dot)(void *ctx, WORD dx, WORD dy);

static inline __attribute__((always_inline)) void ellipse_walk(WORD a, WORD b, ellipse_dot dot, void *ctx)
{
    typedef long long EQ;
    LONG x = a, y = 0;
    ULONG A2 = (ULONG)((LONG)a * a), B2 = (ULONG)((LONG)b * b);
    ULONG TA = A2 + A2, FA = TA + TA, TB = B2 + B2;
    /* 2b^2 * a without a 64-bit multiply (no libgcc call) */
    ULONG lo0 = (TB & 0xffff) * (UWORD)a, hi = (TB >> 16) * (UWORD)a, lo = (hi << 16) + lo0;
    EQ TBa, FB = (EQ)TB + TB, DX, DY = 0, E1, E2;
    BOOL rowdone = FALSE;

    TBa = (EQ)(((unsigned long long)((hi >> 16) + (lo < lo0)) << 32) | lo);
    DX = TBa + TBa;
    E1 = (EQ)TA - TBa + B2;
    E2 = (EQ)TB - DX + A2;

#define ELL_DOTS4 do { \
        if (y <= b) { \
            dot(ctx, (WORD)x, (WORD)y); \
            if (x > 0) dot(ctx, (WORD)-x, (WORD)y); \
            if (y > 0) { dot(ctx, (WORD)x, (WORD)-y); if (x > 0) dot(ctx, (WORD)-x, (WORD)-y); } \
        } \
    } while (0)

    while (E2 < 0) {
        ELL_DOTS4;
        y++;
        DY += FA;
        if (E1 < 0) {
            E1 += DY; E1 += TA;
            E2 += DY;
        } else {
            x--;
            DX -= FB;
            E1 += DY; E1 += TA; E1 -= DX;
            E2 += DY; E2 += TB; E2 -= DX;
        }
    }
    while (x >= 0) {
        ELL_DOTS4;
        rowdone = TRUE;
        x--;
        DX -= FB;
        if (E2 >= 0) {
            E2 += TB; E2 -= DX;
        } else {
            y++;
            rowdone = FALSE;
            DY += FA;
            E2 += TB; E2 += DY; E2 -= DX;
        }
    }
    if (rowdone)
        y++;
    for (; y <= b; y++) {
        if (y > 0) dot(ctx, 0, (WORD)-y);
        dot(ctx, 0, (WORD)y);
    }
#undef ELL_DOTS4
}

#endif
