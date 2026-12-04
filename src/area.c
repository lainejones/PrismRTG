/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (C) 2026 Laine Jones */
/*
 * area.c - AreaEnd's mask, made by the CPU.
 *
 * graphics.library's AreaEnd builds a 1-bit mask of the polygons and
 * ellipses in the RastPort's TmpRas with the Amiga's blitter and hands it
 * to BltPattern. On an RTG screen everything but the last step is the
 * chipset's work in chip RAM: 93-97% of an AreaEnd went there (issue #49).
 * This makes the same mask, bit for bit, in any memory.
 *
 * What the ROM does (Kickstart 3.2.3, read from its code; 3.0 to 3.2.2
 * do the same), and so do we:
 *
 * 1. Every edge that is not horizontal is drawn with the blitter's line
 *    mode, XOR, one dot per row (BLTCON1 SING), from the pen position to
 *    the vertex. Where two edges meet and the outline keeps going up or
 *    keeps going down, the vertex must count once: the second edge is
 *    drawn without its first dot. Where the direction turns, both dots
 *    are drawn and cancel. A polygon's first vertex is put right by one
 *    more XORed dot when its first and last edge run the same way.
 *    An ellipse is XORed with one dot per row and side.
 * 2. The blitter fills each row from the right, exclusive fill: a bit is
 *    set when the number of dots at it and to its right is odd.
 * 3. Every edge (the horizontal ones too) and every ellipse is drawn once
 *    more as a full line, ORed in - or cleared out, when the RastPort's
 *    draw mode is JAM1 and its AreaPtSz is 2 (the ROM compares the two
 *    bytes as one word with 2).
 *
 * The lines are the blitter's (the same octants and error term the ROM
 * sets up), the ellipse is the ROM's own midpoint ellipse with its 64-bit
 * error terms.
 */
#include <exec/types.h>
#include "prismint.h"

/* The mask: rows of bpr bytes (a multiple of 4, so that the fill can go
 * a long at a time). Every figure of a table area_check() passed lies
 * inside it; nothing below checks again, a multiply or a compare per dot
 * is what made the first version slow. */
struct AMask {
    UBYTE *p;
    WORD   bpr, rows;
};

#define OP_XOR 0
#define OP_SET 1
#define OP_CLR 2

#define PUT(ptr, bit, op) do { \
        if ((op) == OP_XOR) *(ptr) ^= (bit); \
        else if ((op) == OP_SET) *(ptr) |= (bit); \
        else *(ptr) &= ~(bit); \
    } while (0)

static inline __attribute__((always_inline)) void a_dot(const struct AMask *m, WORD x, WORD y, const int op)
{
    UBYTE *b = m->p + (LONG)y * m->bpr + (x >> 3);
    UBYTE bit = 0x80 >> (x & 7);
    PUT(b, bit, op);
}

/* The blitter's line from (x1,y1) to (x2,y2): every dot of it or (sing)
 * only the first dot in each row. op and sing are constants where this is
 * called, so each caller gets a loop of its own. */
static inline __attribute__((always_inline)) void a_line_core(const struct AMask *m, WORD x1, WORD y1,
                                                             WORD x2, WORD y2, const int op, const int sing)
{
    WORD dx = x2 - x1, dy = y2 - y1, M, mi, err, i;
    LONG rowstep = m->bpr;
    UBYTE *p = m->p + (LONG)y1 * m->bpr + (x1 >> 3);
    UBYTE bit = 0x80 >> (x1 & 7);
    BOOL left = FALSE;

    if (dx < 0) { dx = -dx; left = TRUE; }
    if (dy < 0) { dy = -dy; rowstep = -rowstep; }
#define XSTEP do { \
        if (left) { if (bit == 0x80) { bit = 1; p--; } else bit <<= 1; } \
        else      { if (bit == 1) { bit = 0x80; p++; } else bit >>= 1; } \
    } while (0)
    if (dy >= dx) {                     /* a row a dot */
        M = dy; mi = dx;
        err = 2 * mi - M;
        for (i = M; i >= 0; i--) {
            PUT(p, bit, op);
            if (err >= 0) { err += 2 * mi - 2 * M; XSTEP; } else err += 2 * mi;
            p += rowstep;
        }
    } else {
        BOOL onedot = FALSE;
        M = dx; mi = dy;
        err = 2 * mi - M;
        for (i = M; i >= 0; i--) {
            if (!sing || !onedot)
                PUT(p, bit, op);
            onedot = TRUE;
            if (err >= 0) { err += 2 * mi - 2 * M; p += rowstep; onedot = FALSE; } else err += 2 * mi;
            XSTEP;
        }
    }
#undef XSTEP
}

static void a_line_xor(const struct AMask *m, WORD x1, WORD y1, WORD x2, WORD y2)
{
    a_line_core(m, x1, y1, x2, y2, OP_XOR, 1);
}

/* bits x1..x2 of one row */
static inline __attribute__((always_inline)) void a_span(const struct AMask *m, WORD x1, WORD x2, WORD y, const int op)
{
    UBYTE *p, *e, lm, rm;
    if (x1 > x2) { WORD t = x1; x1 = x2; x2 = t; }
    p = m->p + (LONG)y * m->bpr + (x1 >> 3);
    e = p + ((x2 >> 3) - (x1 >> 3));
    lm = 0xff >> (x1 & 7);
    rm = 0xff << (7 - (x2 & 7));
    if (p == e) { lm &= rm; PUT(p, lm, op); return; }
    PUT(p, lm, op);
    for (p++; p < e; p++) {
        UBYTE all = 0xff;
        PUT(p, all, op);
    }
    PUT(p, rm, op);
}

static void a_line_set(const struct AMask *m, WORD x1, WORD y1, WORD x2, WORD y2)
{
    if (y1 == y2) a_span(m, x1, x2, y1, OP_SET);
    else a_line_core(m, x1, y1, x2, y2, OP_SET, 0);
}

static void a_line_clr(const struct AMask *m, WORD x1, WORD y1, WORD x2, WORD y2)
{
    if (y1 == y2) a_span(m, x1, x2, y1, OP_CLR);
    else a_line_core(m, x1, y1, x2, y2, OP_CLR, 0);
}

typedef long long Q;

/* The ROM's ellipse: every dot of it, or (onedot) one per row and side
 * and none on the vertical axis. x runs from a down to 0 and y from 0 up
 * to b; dn and up are the rows cy+y and cy-y. */
static inline __attribute__((always_inline)) void a_ellipse_core(const struct AMask *m, WORD cx, WORD cy,
                                                                WORD a, WORD b, const int op, const int onedot)
{
    LONG x = a, y = 0;
    ULONG A2 = (ULONG)((LONG)a * a), B2 = (ULONG)((LONG)b * b);
    ULONG TA = A2 + A2, FA = TA + TA, TB = B2 + B2;
    ULONG lo0 = (TB & 0xffff) * (UWORD)a, hi = (TB >> 16) * (UWORD)a, lo = (hi << 16) + lo0;
    union { Q q; struct { LONG h; ULONG l; } s; } pr;
    Q TBa, FB = (Q)TB + TB, DX, DY = 0, E1, E2;
    BOOL rowdone = FALSE;
    LONG bpr = m->bpr;
    UBYTE *dn = m->p + (LONG)cy * bpr, *up = dn;

    pr.s.l = lo;
    pr.s.h = (hi >> 16) + (lo < lo0);
    TBa = pr.q;
    DX = TBa + TBa;
    E1 = (Q)TA - TBa + B2;
    E2 = (Q)TB - DX + A2;

#define DOT(row, xx) do { WORD x_ = (xx); UBYTE *q_ = (row) + (x_ >> 3); UBYTE b_ = 0x80 >> (x_ & 7); \
                          PUT(q_, b_, op); } while (0)
#define DOTS4 do { \
        if (y <= b) { \
            DOT(dn, cx + x); \
            if (onedot || x > 0) DOT(dn, cx - x); \
            if (y > 0) { DOT(up, cx + x); if (onedot || x > 0) DOT(up, cx - x); } \
        } \
    } while (0)
#define YSTEP do { y++; dn += bpr; up -= bpr; } while (0)

    while (E2 < 0) {
        if (!onedot || x != 0)
            DOTS4;
        YSTEP;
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
        if (onedot) {
            if (!rowdone && x != 0) { DOTS4; rowdone = TRUE; }
        } else {
            DOTS4;
            rowdone = TRUE;
        }
        x--;
        DX -= FB;
        if (E2 >= 0) {
            E2 += TB; E2 -= DX;
        } else {
            YSTEP;
            rowdone = FALSE;
            DY += FA;
            E2 += TB; E2 += DY; E2 -= DX;
        }
    }
    if (!onedot) {
        if (rowdone)
            YSTEP;
        for (; y <= b; ) {
            if (y > 0) DOT(up, cx);
            DOT(dn, cx);
            YSTEP;
        }
    }
#undef DOTS4
#undef DOT
#undef YSTEP
}

static void a_ellipse_xor(const struct AMask *m, WORD cx, WORD cy, WORD a, WORD b)
{
    a_ellipse_core(m, cx, cy, a, b, OP_XOR, 1);
}

static void a_ellipse_set(const struct AMask *m, WORD cx, WORD cy, WORD a, WORD b)
{
    a_ellipse_core(m, cx, cy, a, b, OP_SET, 0);
}

static void a_ellipse_clr(const struct AMask *m, WORD cx, WORD cy, WORD a, WORD b)
{
    a_ellipse_core(m, cx, cy, a, b, OP_CLR, 0);
}

/* The blitter's exclusive fill, descending: in each row, from the right,
 * a bit comes out set when an odd number of bits were set at it and to
 * its right. */
static void a_fill(UBYTE *p, WORD bpr, WORD rows)
{
    WORD y, i, n = bpr >> 2;
    for (y = 0; y < rows; y++, p += bpr) {
        ULONG *w = (ULONG *)(p + bpr);
        ULONG carry = 0;
        for (i = 0; i < n; i++) {
            ULONG t = *--w;
            if (!t) {
                if (carry)
                    *w = carry;
                continue;
            }
            t ^= t << 1;
            t ^= t << 2;
            t ^= t << 4;
            t ^= t << 8;
            t ^= t << 16;
            t ^= carry;
            *w = t;
            carry = (LONG)t < 0 ? 0xffffffffUL : 0;
        }
    }
}

/* Can we make this table's mask the way the ROM would? Gives the bounding
 * box (x0 y0 x1 y1, x0 not yet rounded down). No: the ROM gets the call. */
BOOL area_check(const WORD *v, const UBYTE *f, WORD n, WORD *box)
{
    WORD i, x0, y0, x1, y1, px = 0, py = 0;
    BOOL pen = FALSE;

    if (n < 2)
        return FALSE;
    x0 = x1 = v[0];
    y0 = y1 = v[1];
    for (i = 0; i < n; i++) {
        WORD x = v[i * 2], y = v[i * 2 + 1];
        UBYTE fl = f[i];
        if (x < -8192 || x > 8191 || y < -8192 || y > 8191 || (fl & 0x78))
            return FALSE;
        if (x < x0) x0 = x;
        if (x > x1) x1 = x;
        if (y < y0) y0 = y;
        if (y > y1) y1 = y;
        if (fl & 0x80) {
            WORD x2, y2;
            if (i + 1 >= n || f[i + 1] != 2 || (fl & 3) != 3)
                return FALSE;
            x2 = v[i * 2 + 2]; y2 = v[i * 2 + 3];
            if (x2 < x || y2 < y || x2 > 8191 || y2 > 8191 || ((x + x2) & 1) || ((y + y2) & 1))
                return FALSE;
            if (x2 > x1) x1 = x2;
            if (y2 > y1) y1 = y2;
            i++;
            pen = FALSE;                /* a line straight after an ellipse: the ROM's business */
        } else if (fl & 2) {
            WORD dx = x - px, dy = y - py;
            if (!pen || ((fl & 1) != 0) != (dy != 0))
                return FALSE;
            if (dx < 0) dx = -dx;
            if (dy < 0) dy = -dy;
            if (dx > 1023 || dy > 1023)
                return FALSE;           /* the ROM draws longer lines in pieces */
            px = x; py = y;
        } else if (fl == 0) {
            px = x; py = y;
            pen = TRUE;
        } else
            return FALSE;
    }
    if (y1 - y0 >= 4096 || x1 - x0 >= 8192)
        return FALSE;
    box[0] = x0; box[1] = y0; box[2] = x1; box[3] = y1;
    return TRUE;
}

/* The mask of a table area_check() passed: rows of bpr bytes (a multiple
 * of 4), its first bit at (ox, oy). Not inlined: inlined into h_AreaEnd
 * by -flto, it drew area fills 4% slower. */
__attribute__((noinline))
void area_mask(UBYTE *buf, WORD bpr, WORD rows, const WORD *v, const UBYTE *f, WORD n,
               WORD ox, WORD oy, BOOL clearOutline)
{
    struct AMask m = { buf, bpr, rows };
    WORD i, cpx = 0, cpy = 0;
    BYTE dir = 0, first = 1;            /* 0 down, 1 up, -1 no edge yet */
    ULONG *z = (ULONG *)buf;
    LONG k;

    for (k = ((LONG)bpr * rows) >> 2; k > 0; k--)
        *z++ = 0;
    for (i = 0; i < n; i++) {
        WORD x = v[i * 2] - ox, y = v[i * 2 + 1] - oy;
        UBYTE fl = f[i];
        if (fl & 1) {
            BOOL firstdot = TRUE;
            if (fl & 0x80) {
                WORD x2 = v[i * 2 + 2] - ox, y2 = v[i * 2 + 3] - oy;
                WORD cx = (WORD)(x + x2) >> 1, cy = (WORD)(y + y2) >> 1;
                a_ellipse_xor(&m, cx, cy, x2 - cx, y2 - cy);
                i++;
                continue;
            }
            if (dir == 0) {
                if (y > cpy) firstdot = FALSE; else dir = 1;
            } else if (dir > 0) {
                if (y < cpy) firstdot = FALSE; else dir = 0;
            } else
                dir = (y < cpy) ? 1 : 0;
            if (!firstdot)
                a_dot(&m, cpx, cpy, OP_XOR);    /* the line's own first dot takes it away again */
            a_line_xor(&m, cpx, cpy, x, y);
            if (first < 0)
                first = dir;
        } else if (!(fl & 0x82)) {
            if (first == dir && dir >= 0)
                a_dot(&m, cpx, cpy, OP_XOR);
            dir = first = -1;
        }
        cpx = x; cpy = y;
    }
    if (first == dir && dir >= 0)
        a_dot(&m, cpx, cpy, OP_XOR);

    a_fill(buf, bpr, rows);

    for (i = 0; i < n; i++) {
        WORD x = v[i * 2] - ox, y = v[i * 2 + 1] - oy;
        UBYTE fl = f[i];
        if (fl & 2) {
            if (fl & 0x80) {
                WORD x2 = v[i * 2 + 2] - ox, y2 = v[i * 2 + 3] - oy;
                WORD cx = (WORD)(x + x2) >> 1, cy = (WORD)(y + y2) >> 1;
                if (clearOutline) a_ellipse_clr(&m, cx, cy, x2 - cx, y2 - cy);
                else a_ellipse_set(&m, cx, cy, x2 - cx, y2 - cy);
                i++;
                continue;
            }
            if (clearOutline) a_line_clr(&m, cpx, cpy, x, y);
            else a_line_set(&m, cpx, cpy, x, y);
        }
        cpx = x; cpy = y;
    }
}
