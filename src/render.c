/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones
 * Copyright (C) 2026 Stefan Reinauer */
/*
 * render.c - graphics.library drawing into Prism bitmaps.
 *
 * Prism bitmaps are chunky: 1 byte per pixel (pens, the screen's palette
 * on the DAC), 2 bytes (16-bit RGB in the board's byte order) or 3/4 bytes
 * (true colour). Callers still draw with pens; a 16-bit bitmap converts each
 * pen through its screen's pen table (penTab), a 24/32-bit one through the
 * screen's colours (rgbTab) and the pixel format, when the pixel is written.
 *
 * Each h_<Function> handler checks whether its target is a Prism bitmap;
 * if not it returns 0 and the original graphics.library function runs.
 * Rendering is done on the CPU, with the board's blitter for solid fills
 * and copies inside VRAM. Drawing holds `lock`, which also serialises the
 * board's registers and the static row buffers.
 *
 * Coordinates: "rp" coordinates are what the caller passes (relative to
 * its layer), "bitmap" coordinates index the BitMap actually drawn into.
 * clip_rp() walks a layer's ClipRects and calls back once per visible or
 * backed-up piece with the bitmap-coordinate rectangle and the offset
 * bitmap = rp + (ox, oy).
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/execbase.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <graphics/clip.h>
#include <graphics/layers.h>
#include <graphics/regions.h>
#include <graphics/text.h>
#include <graphics/scale.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <string.h>
#include "prismint.h"
#include "copyrow.h"

/* WaitBlit() only waits for the blit that is running. AreaEnd and Flood
 * can leave their fill queued behind other blits, and then a WaitBlit()
 * returns while the mask is still being drawn: in Amiberry 8.3 every area
 * fill on a 32-bit screen lost its top rows (2026-10-07). OwnBlitter()
 * returns only when everything queued ahead has gone; a task that owns the
 * blitter already must not call it again (it would wait for itself). */
void blit_settle(void)
{
    if (GfxBase->BlitOwner == FindTask(NULL)) {
        WaitBlit();
        return;
    }
    OwnBlitter();
    WaitBlit();
    DisownBlitter();
}

#define MAXW 4096
/* rowA is long-aligned (text expansion writes it a long at a time) and
 * has room for a whole last group of 8 */
static ULONG rowAbuf[MAXW / 4 + 2];
#define rowA ((UBYTE *)rowAbuf)
static UBYTE rowB[MAXW], rowC[MAXW], rowT[MAXW];
static UWORD wA[MAXW], wB[MAXW];
/* also the row buffer of the cgx and Picasso96 callbacks (prismint.h) */
ULONG rgbRow[MAXW + 8];              /* blits' RGB row; text's row buffer too */
/* rowW is long-aligned with room for a whole last group of 8 pixels */
#define rowWbuf rgbRow                /* text runs under the lock like a blit:
                                         never while rgbRow is in use */
UBYTE dbgOn;
#define rowW ((UBYTE *)rowWbuf)

/* Nearest pen to an RGB colour (format conversions into pen bitmaps, the
 * software pointer, composition): green weighs most, blue least. The last
 * answer is kept - conversions ask for the same colour many times. */
volatile ULONG paletteGen;

UBYTE pen_nearest(const ULONG *tab, ULONG c)
{
    static const ULONG *lastTab;
    static ULONG lastC, lastGen;
    static UBYTE lastPen;
    UWORD i, best = 0;
    LONG bd = 0x7fffffff;
    if (!tab)
        return 0;
    c &= 0xffffff;
    if (tab == lastTab && c == lastC && lastGen == paletteGen)
        return lastPen;
    for (i = 0; i < 256; i++) {
        LONG dr = (LONG)((tab[i] >> 16) & 255) - ((c >> 16) & 255);
        LONG dg = (LONG)((tab[i] >> 8) & 255) - ((c >> 8) & 255);
        LONG db = (LONG)(tab[i] & 255) - (c & 255);
        LONG dd = dr * dr * 3 + dg * dg * 4 + db * db * 2;
        if (dd < bd) {
            bd = dd; best = i;
            if (!dd)
                break;
        }
    }
    lastTab = tab; lastC = c; lastPen = best; lastGen = paletteGen;
    return best;
}

/* ---- surfaces: planar, 8-bit chunky or 16-bit chunky ---------------- */

struct Surf {
    UBYTE          *pix;        /* chunky pixels, NULL = planar          */
    ULONG           bpr;        /* bytes per row (planar: one plane's)   */
    UBYTE           bpp;        /* 0 = planar, 1 = pens, 2/3/4 = RGB     */
    UWORD          *penTab;     /* 16-bit: pen -> pixel                  */
    ULONG          *rgbTab;     /* pen -> 0x00RRGGBB, if known           */
    UBYTE           fmt;        /* chunky: enum PrismFormat              */
    struct BitMap  *bm;
    WORD            w, h;
    struct PBitMap *p;          /* Prism bitmap behind pix, if any       */
};

/* surf_of with the PBitMap already looked up (p = pbm_get(bm), or NULL):
 * the callbacks are handed theirs, and a blit used to look the same bitmap
 * up five times (ClipBlit on the 68030, profiled 2026-10-15) */
static void surf_from(struct BitMap *bm, struct PBitMap *p, struct Surf *s)
{
    s->bm = bm;
    s->p = p;
    if (p) {
        s->pix = p->pix;
        s->bpr = p->bpr;
        s->bpp = p->bpp;
        s->penTab = p->penTab;
        s->rgbTab = p->rgbTab;
        s->fmt = p->fmt;
        s->w = p->w;
        s->h = p->h;
    } else {
        UWORD planeBytes = plane_row(bm);
        s->pix = NULL;
        s->bpr = planeBytes;
        s->bpp = 0;
        s->penTab = NULL;
        s->rgbTab = NULL;
        s->fmt = PF_CLUT8;
        s->w = planeBytes * 8;
        s->h = bm->Rows;
    }
}

static void surf_of(struct BitMap *bm, struct Surf *s)
{
    surf_from(bm, pbm_get(bm), s);
}

/* 16-bit pixel back to a pen: exact match in the table, else pen 0. */
static UBYTE pen_of(const UWORD *tab, UWORD v)
{
    UWORD i;
    if (tab)
        for (i = 0; i < 256; i++)
            if (tab[i] == v)
                return i;
    return 0;
}

/* 24/32-bit: a pen's colour, and a colour back to a pen (exact match,
 * else pen 0). */
static inline ULONG pen_rgb(const ULONG *tab, UBYTE pen)
{
    return tab ? tab[pen] : pen * 0x010101UL;
}

static UBYTE pen_of_rgb(const ULONG *tab, ULONG c)
{
    /* neighbouring pixels are mostly the same colour: remember the last
     * answer (checked against the table, which may have changed) */
    static const ULONG *lastTab;
    static ULONG lastC;
    static UBYTE lastPen;
    UWORD i;
    c &= 0xffffff;
    if (!tab)
        return 0;
    if (tab == lastTab && c == lastC && tab[lastPen] == c)
        return lastPen;
    for (i = 0; i < 256; i++)
        if (tab[i] == c) {
            lastTab = tab; lastC = c; lastPen = i;
            return i;
        }
    return 0;
}

/* Planar to chunky: p2c[b] spreads a plane byte's 8 bits (MSB = leftmost
 * pixel) into 8 bytes of 0/1, as two big-endian longs. A row converts a
 * plane byte at a time - two ORs per plane per 8 pixels. */
static ULONG p2c[256][2];
static ULONG p2cRow[(MAXW / 8 + 8) * 2];

static void p2c_init(void)
{
    UWORD b;
    for (b = 0; b < 256; b++) {
        p2c[b][0] = ((ULONG)(b >> 7 & 1) << 24) | ((ULONG)(b >> 6 & 1) << 16) |
                    ((ULONG)(b >> 5 & 1) << 8) | (b >> 4 & 1);
        p2c[b][1] = ((ULONG)(b >> 3 & 1) << 24) | ((ULONG)(b >> 2 & 1) << 16) |
                    ((ULONG)(b >> 1 & 1) << 8) | (b & 1);
    }
}

/* 5 or more planes, 32 pixels at a time, in assembly (p2c.S, generated
 * and self-tested by tools/gen_p2c.py): one long per plane through an 8x8
 * bit transpose and a byte transpose, ~5.5 instructions a pixel where the
 * compiler's version of the same thing took 14. Missing planes read from a
 * row of zeros (or ones). Reads up to 3 bytes past the row's end. */
void p2c8(const UBYTE **planes, ULONG *out, ULONG groups);

static UBYTE p2cZero[MAXW / 8 + 8], p2cOnes[MAXW / 8 + 8];

static void planar_read32(struct BitMap *bm, WORD x, WORD y, WORD n, UBYTE *out)
{
    const UBYTE *pp[8];
    WORD bx0 = x >> 3, nb = ((x + n - 1) >> 3) - bx0 + 1;
    ULONG off = (ULONG)y * bm->BytesPerRow + bx0;
    int i;

    for (i = 0; i < 8; i++) {
        const UBYTE *pl = i < bm->Depth ? bm->Planes[i] : NULL;
        if (!pl) {
            pp[i] = p2cZero;
        } else if (pl == (UBYTE *)-1) {
            if (!p2cOnes[0])
                memset(p2cOnes, 0xff, sizeof(p2cOnes));
            pp[i] = p2cOnes;
        } else {
            pp[i] = pl + off;
        }
    }
    if (!(x & 7) && !(n & 31) && !((ULONG)out & 1)) {
        p2c8(pp, (ULONG *)out, n >> 5);         /* aligned: straight out */
        return;
    }
    p2c8(pp, p2cRow, (nb + 3) >> 2);
    CopyMem((UBYTE *)p2cRow + (x & 7), out, n);
}

/* h rows of whole 32-pixel groups from a byte-aligned x, straight into
 * 8-bit rows `dbpr` apart: the plane pointers are set up once. FALSE = not
 * that shape, nothing done. */
static BOOL planar_block(struct BitMap *bm, WORD x, WORD y, WORD w, WORD h, UBYTE *dst,
                         ULONG dbpr)
{
    const UBYTE *pp[8];
    ULONG step[8];
    int i;

    if (bm->Depth < 5 || (x & 7) || (w & 31) || ((ULONG)dst & 1) || (dbpr & 1))
        return FALSE;
    for (i = 0; i < 8; i++) {
        const UBYTE *pl = i < bm->Depth ? bm->Planes[i] : NULL;
        step[i] = 0;
        if (!pl) {
            pp[i] = p2cZero;
        } else if (pl == (UBYTE *)-1) {
            if (!p2cOnes[0])
                memset(p2cOnes, 0xff, sizeof(p2cOnes));
            pp[i] = p2cOnes;
        } else {
            pp[i] = pl + (ULONG)y * bm->BytesPerRow + (x >> 3);
            step[i] = bm->BytesPerRow;
        }
    }
    for (; h > 0; h--, dst += dbpr) {
        p2c8(pp, (ULONG *)dst, w >> 5);
        for (i = 0; i < 8; i++)
            pp[i] += step[i];
    }
    return TRUE;
}

static void planar_read(struct BitMap *bm, WORD x, WORD y, WORD n, UBYTE *out)
{
    WORD bx0 = x >> 3, nb = ((x + n - 1) >> 3) - bx0 + 1, k;
    ULONG *acc = p2cRow;
    UBYTE pl;

    if (bm->Depth >= 5) {
        planar_read32(bm, x, y, n, out);
        return;
    }
    if (!p2c[1][1])
        p2c_init();
    memset(acc, 0, (ULONG)nb * 8);
    for (pl = 0; pl < bm->Depth && pl < 8; pl++) {
        const UBYTE *row = bm->Planes[pl];
        if (!row)
            continue;                         /* NULL plane = all zero  */
        if (row == (UBYTE *)-1) {             /* -1 plane = all ones    */
            ULONG m = 0x01010101UL << pl;
            for (k = 0; k < nb * 2; k++) acc[k] |= m;
            continue;
        }
        row += (ULONG)y * bm->BytesPerRow + bx0;
        for (k = 0; k < nb; k++) {
            const ULONG *t = p2c[row[k]];
            acc[k * 2] |= t[0] << pl;
            acc[k * 2 + 1] |= t[1] << pl;
        }
    }
    CopyMem((UBYTE *)acc + (x & 7), out, n);
}

/* Read n pixels at (x,y) as pens. */
static void surf_read(struct Surf *s, WORD x, WORD y, WORD n, UBYTE *out)
{
    WORD i;

    if (s->bpp == 1) {
        CopyMem(s->pix + (ULONG)y * s->bpr + x, out, n);
        return;
    }
    if (s->bpp == 2) {
        const UWORD *row = (const UWORD *)(s->pix + (ULONG)y * s->bpr) + x;
        for (i = 0; i < n; i++)
            out[i] = pen_of(s->penTab, row[i]);
        return;
    }
    if (s->bpp >= 3) {
        const UBYTE *sp = s->pix + (ULONG)y * s->bpr + (ULONG)x * s->bpp;
        for (i = 0; i < n; i++, sp += s->bpp)
            out[i] = pen_of_rgb(s->rgbTab, pf_get(s->fmt, sp));
        return;
    }
    planar_read(s->bm, x, y, n, out);
}

/* Read n pixels as 16-bit values, pens converted through tab. */
static void surf_read16(struct Surf *s, WORD x, WORD y, WORD n, UWORD *out, const UWORD *tab,
                        UBYTE dfmt)
{
    WORD i;
    if (s->bpp == 2 && s->fmt == dfmt) {
        CopyMem(s->pix + (ULONG)y * s->bpr + x * 2, out, n * 2);
        return;
    }
    if (s->bpp >= 2) {
        const UBYTE *sp = s->pix + (ULONG)y * s->bpr + (ULONG)x * s->bpp;
        for (i = 0; i < n; i++, sp += s->bpp) {
            ULONG c = pf_get(s->fmt, sp);
            out[i] = rgb16(dfmt, c >> 16, c >> 8, c);
        }
        return;
    }
    surf_read(s, x, y, n, rowT);
    for (i = 0; i < n; i++)
        out[i] = tab ? tab[rowT[i]] : rowT[i];
}

/* Read n pixels as 0x00RRGGBB; pens through ptab. */
static void surf_rgb(struct Surf *s, WORD x, WORD y, WORD n, ULONG *out, const ULONG *ptab)
{
    WORD i;
    if (s->bpp >= 2) {
        const UBYTE *sp = s->pix + (ULONG)y * s->bpr + (ULONG)x * s->bpp;
        for (i = 0; i < n; i++, sp += s->bpp)
            out[i] = pf_get(s->fmt, sp);
        return;
    }
    surf_read(s, x, y, n, rowT);
    for (i = 0; i < n; i++)
        out[i] = pen_rgb(ptab, rowT[i]);
}

/* Pens into a planar bitmap, a destination byte (8 pixels) at a time: each
 * pixel's pen is looked up once for its place in the byte, giving its bit
 * in all eight plane bytes (planes 0-3 in the first long, 4-7 in the
 * second), and each plane's byte is then written once. It used to set or
 * clear one bit per pixel per plane: Workbench copies the 16-bit screen
 * into planar bitmaps while it opens a drawer, and that loop was 37% of
 * the time on the A2000 (2026-10-20). Only the planes in mask change;
 * NULL and -1 planes (all 0 / all 1) are left alone. */
static ULONG c2pT[8][256][2];
static UBYTE c2pReady;

static void c2p_init(void)
{
    UWORD pos, pen, k;
    for (pos = 0; pos < 8; pos++)
        for (pen = 0; pen < 256; pen++) {
            ULONG a = 0, b = 0;
            for (k = 0; k < 8; k++)
                if (pen & (1 << k)) {
                    ULONG bit = (ULONG)(0x80 >> pos) << (8 * (3 - (k & 3)));
                    if (k < 4) a |= bit; else b |= bit;
                }
            c2pT[pos][pen][0] = a;
            c2pT[pos][pen][1] = b;
        }
    c2pReady = 1;
}

static void planar_write(struct BitMap *bm, WORD x, WORD y, WORD n, const UBYTE *in, UBYTE mask)
{
    UBYTE *rows[8];
    UBYTE pl, np = 0, idx[8];
    WORD bx, bx1 = (x + n - 1) >> 3;
    const UBYTE *p = in;

    if (n <= 0)
        return;
    if (!c2pReady)
        c2p_init();
    for (pl = 0; pl < bm->Depth && pl < 8; pl++) {
        UBYTE *row = bm->Planes[pl];
        if (!(mask & (1 << pl)) || !row || row == (UBYTE *)-1)
            continue;
        rows[np] = row + (ULONG)y * bm->BytesPerRow;
        idx[np++] = pl;
    }
    if (!np)
        return;
    for (bx = x >> 3; bx <= bx1; bx++) {
        WORD first = bx == (x >> 3) ? (x & 7) : 0;
        WORD last = bx == bx1 ? ((x + n - 1) & 7) : 7;
        UBYTE bmask = (UBYTE)((0xff >> first) & (0xff << (7 - last)));
        ULONG a = 0, b = 0;
        UBYTE k;
        if (bmask == 0xff) {
            /* a whole byte, written out: amiga-gcc 6.5 compiled the loop
             * below so that it lost the first pixel of every whole byte
             * after a partial one (right on the PC, wrong on the A2000) */
            const ULONG *t0 = c2pT[0][p[0]], *t1 = c2pT[1][p[1]], *t2 = c2pT[2][p[2]], *t3 = c2pT[3][p[3]];
            const ULONG *t4 = c2pT[4][p[4]], *t5 = c2pT[5][p[5]], *t6 = c2pT[6][p[6]], *t7 = c2pT[7][p[7]];
            a = t0[0] | t1[0] | t2[0] | t3[0] | t4[0] | t5[0] | t6[0] | t7[0];
            b = t0[1] | t1[1] | t2[1] | t3[1] | t4[1] | t5[1] | t6[1] | t7[1];
            p += 8;
        } else {
            WORD cnt = last - first + 1;
            const ULONG *t = c2pT[first][0];
            while (cnt-- > 0) {
                a |= t[(ULONG)*p * 2];
                b |= t[(ULONG)*p * 2 + 1];
                p++;
                t += 256 * 2;
            }
        }
        for (k = 0; k < np; k++) {
            UBYTE q = idx[k];
            UBYTE v = (UBYTE)((q < 4 ? a : b) >> (8 * (3 - (q & 3))));
            UBYTE *d = rows[k] + bx;
            *d = bmask == 0xff ? v : (UBYTE)((*d & ~bmask) | (v & bmask));
        }
    }
}

/* Write n pens at (x,y); only the bits in mask change (pen surfaces). */
static void surf_write(struct Surf *s, WORD x, WORD y, WORD n, const UBYTE *in, UBYTE mask)
{
    struct BitMap *bm;
    UBYTE pl;
    WORD i;

    if (s->bpp == 1) {
        UBYTE *row = s->pix + (ULONG)y * s->bpr + x;
        if (mask == 0xff) {
            copy_row(in, row, n);
        } else {
            for (i = 0; i < n; i++)
                row[i] = (row[i] & ~mask) | (in[i] & mask);
        }
        return;
    }
    if (s->bpp == 2) {
        UWORD *row = (UWORD *)(s->pix + (ULONG)y * s->bpr) + x;
        if (mask)
            for (i = 0; i < n; i++)
                row[i] = s->penTab ? s->penTab[in[i]] : in[i];
        return;
    }
    if (s->bpp >= 3) {
        UBYTE *dp = s->pix + (ULONG)y * s->bpr + (ULONG)x * s->bpp;
        if (mask)
            for (i = 0; i < n; i++, dp += s->bpp)
                pf_put(s->fmt, pen_rgb(s->rgbTab, in[i]), dp);
        return;
    }
    bm = s->bm;
    planar_write(bm, x, y, n, in, mask);
    (void)pl; (void)i;
}

/* Blitter minterm with A = all ones: f(B = source, C = destination). */
static void combine2(const UBYTE *b, const UBYTE *c, UBYTE *out, WORD n, UBYTE mt)
{
    UBYTE m80 = (mt & 0x80) ? 0xff : 0, m40 = (mt & 0x40) ? 0xff : 0;
    UBYTE m20 = (mt & 0x20) ? 0xff : 0, m10 = (mt & 0x10) ? 0xff : 0;
    WORD i;
    for (i = 0; i < n; i++) {
        UBYTE B = b[i], C = c[i];
        out[i] = (B & C & m80) | (B & ~C & m40) | (~B & C & m20) | (~B & ~C & m10);
    }
}

static void combine16(const UWORD *b, const UWORD *c, UWORD *out, WORD n, UBYTE mt)
{
    UWORD m80 = (mt & 0x80) ? 0xffff : 0, m40 = (mt & 0x40) ? 0xffff : 0;
    UWORD m20 = (mt & 0x20) ? 0xffff : 0, m10 = (mt & 0x10) ? 0xffff : 0;
    WORD i;
    for (i = 0; i < n; i++) {
        UWORD B = b[i], C = c[i];
        out[i] = (B & C & m80) | (B & ~C & m40) | (~B & C & m20) | (~B & ~C & m10);
    }
}

static void combine32(const ULONG *b, const ULONG *c, ULONG *out, WORD n, UBYTE mt)
{
    ULONG m80 = (mt & 0x80) ? ~0UL : 0, m40 = (mt & 0x40) ? ~0UL : 0;
    ULONG m20 = (mt & 0x20) ? ~0UL : 0, m10 = (mt & 0x10) ? ~0UL : 0;
    WORD i;
    for (i = 0; i < n; i++) {
        ULONG B = b[i], C = c[i];
        out[i] = (B & C & m80) | (B & ~C & m40) | (~B & C & m20) | (~B & ~C & m10);
    }
}

/* Clip a source/destination rectangle pair to both surfaces. */
static BOOL clip2(struct Surf *s, WORD *sx, WORD *sy, struct Surf *d, WORD *dx, WORD *dy,
                  WORD *w, WORD *h)
{
    WORD t;
    if (*sx < 0) { *dx -= *sx; *w += *sx; *sx = 0; }
    if (*sy < 0) { *dy -= *sy; *h += *sy; *sy = 0; }
    if (*dx < 0) { *sx -= *dx; *w += *dx; *dx = 0; }
    if (*dy < 0) { *sy -= *dy; *h += *dy; *dy = 0; }
    if ((t = s->w - *sx) < *w) *w = t;
    if ((t = s->h - *sy) < *h) *h = t;
    if ((t = d->w - *dx) < *w) *w = t;
    if ((t = d->h - *dy) < *h) *h = t;
    if (*w > MAXW) *w = MAXW;
    return *w > 0 && *h > 0;
}

/* BltBitMap semantics between any two surfaces. Caller holds lock. */
static void fill(struct PBitMap *p, WORD x0, WORD y0, WORD x1, WORD y1,
                 UBYTE pen, UBYTE mask, BOOL xor);

/* blit's fast path (out of line: inlined it made blit's frame 60 bytes
 * bigger, on the caller's stack). FALSE: not done, or a copy that failed
 * and can be done again. */
static __attribute__((noinline)) BOOL blit_vram(struct PBitMap *p, WORD sx, WORD sy, WORD dx,
                                                WORD dy, WORD w, WORD h)
{
    if (!p->blitFits || !HW_OK(p) || !p->bd->copyRect)
        return FALSE;
    p->bd->copyRect(p->bd, p->vramOff, p->bpr, p->bpp, sx, sy, dx, dy, w, h);
    return !(p->bd->flags & PBF_ACCEL_BROKEN) ||
           (sx < dx + w && dx < sx + w && sy < dy + h && dy < sy + h);
}

/* Planes to planes, as the blitter would: for each plane of the
 * destination in mask, each row's source bits shifted to the destination's
 * position a byte at a time, the minterm applied bit-wise (A all ones, B the
 * source, C the destination), the edges masked. Source planes past its
 * depth, or NULL, are 0; -1 planes are 1; NULL and -1 destination planes
 * are left alone. Rows go bottom-up when a bitmap copies down onto itself;
 * a row is read whole before it is written, so overlap within a row is
 * safe. Used for planar bitmaps the blitter cannot reach (fast RAM):
 * through chunky pixels and back, Workbench's 120 such blits while it opens
 * a drawer were most of the 3.3 s it took on the A2000 (2026-10-20). */
static UBYTE pbRow[MAXW / 8 + 4];

static __attribute__((noinline)) void planar_blit(struct BitMap *sb, WORD sx, WORD sy,
                                                  struct BitMap *db, WORD dx, WORD dy,
                                                  WORD w, WORD h, UBYTE mt, UBYTE mask)
{
    UBYTE m80 = (mt & 0x80) ? 0xff : 0, m40 = (mt & 0x40) ? 0xff : 0;
    UBYTE m20 = (mt & 0x20) ? 0xff : 0, m10 = (mt & 0x10) ? 0xff : 0;
    WORD dbx0 = dx >> 3, nb = ((dx + w - 1) >> 3) - dbx0 + 1;
    UBYTE lmask = 0xff >> (dx & 7), rmask = (UBYTE)(0xff << (7 - ((dx + w - 1) & 7)));
    LONG sbit0 = (LONG)dbx0 * 8 - dx + sx;         /* source bit under destination byte dbx0 */
    WORD sbpr = sb->BytesPerRow, y, y0, y1, step, k;
    UBYTE pl;

    if (w <= 0 || h <= 0 || nb <= 0)
        return;
    if (nb == 1)
        lmask &= rmask;
    if (sb == db && dy > sy) { y0 = h - 1; y1 = -1; step = -1; }
    else                     { y0 = 0;     y1 = h;  step = 1;  }
    for (pl = 0; pl < db->Depth && pl < 8; pl++) {
        UBYTE *dplane = db->Planes[pl];
        const UBYTE *splane = pl < sb->Depth ? sb->Planes[pl] : NULL;
        if (!(mask & (1 << pl)) || !dplane || dplane == (UBYTE *)-1)
            continue;
        for (y = y0; y != y1; y += step) {
            UBYTE *drow = dplane + (ULONG)(dy + y) * db->BytesPerRow + dbx0;
            if (!splane || splane == (const UBYTE *)-1) {
                memset(pbRow, splane ? 0xff : 0, nb);
            } else {
                const UBYTE *srow = splane + (ULONG)(sy + y) * sbpr;
                for (k = 0; k < nb; k++) {
                    LONG b = sbit0 + (LONG)k * 8;  /* may be off the row: those bits are masked */
                    LONG i = b >> 3;               /* (arithmetic shift: floor) */
                    UWORD v = (i >= 0 && i < sbpr ? srow[i] << 8 : 0) |
                              (i + 1 >= 0 && i + 1 < sbpr ? srow[i + 1] : 0);
                    pbRow[k] = (UBYTE)((v << (b & 7)) >> 8);
                }
            }
            for (k = 0; k < nb; k++) {
                UBYTE B = pbRow[k], C = drow[k];
                UBYTE out = (B & C & m80) | (B & ~C & m40) | (~B & C & m20) | (~B & ~C & m10);
                UBYTE m = k == 0 ? lmask : k == nb - 1 ? rmask : 0xff;
                drow[k] = (UBYTE)((C & ~m) | (out & m));
            }
        }
    }
}

/* The planes a pen source has, as a pen mask: a planar bitmap's depth (the
 * Amiga blits min(source, destination) planes, the destination's others
 * stay: icon.library inverts a selected icon by a 2-plane NOT-source blit
 * over its image, pens 0-3 to 3-0), a chunky one's. 0 for direct colour. */
static UBYTE src_planes(const struct Surf *s)
{
    UBYTE depth = s->pix ? (s->p ? s->p->depth : 8) : s->bm->Depth;
    if (s->bpp >= 2)
        return 0;
    return depth >= 8 ? 0xff : (1 << depth) - 1;
}

/* Rows that move sideways by less than this overlap themselves closely. In
 * VRAM the CPU does not cache, reading that near to what was just written can
 * be very slow: a 968x566 window at 32 bits, 2 pixels to the side, took 86 ms
 * by memmove and takes 6 by a row in fast RAM (PiStorm, Raspberry Pi CM5;
 * 64 bytes and more: 6 either way). Every step of a window moved with its
 * contents is such a copy. */
#define NEAR_BYTES 64

/* Such rows, h of them, each read whole before it is written. d: the first
 * one's new place, shift bytes after the old one. */
static __attribute__((noinline)) void shift_rows(UBYTE *d, LONG shift, ULONG bpr, ULONG bytes, WORD h)
{
    UBYTE *row = (UBYTE *)rgbRow + ((ULONG)(d - shift) & 3);    /* both read and written by aligned longwords */
    for (; h > 0; h--, d += bpr) {
        copy_row(d - shift, row, bytes);
        copy_row(row, d, bytes);
    }
}

static void blit(struct Surf *s, WORD sx, WORD sy, struct Surf *d, WORD dx, WORD dy,
                 WORD w, WORD h, UBYTE mt, UBYTE mask)
{
    WORD y, y0, y1, step;
    BOOL same, copy = (mt & 0xf0) == 0xc0;

    if (!clip2(s, &sx, &sy, d, &dx, &dy, &w, &h))
        return;
    if (!s->pix && !d->pix) {             /* planes to planes (fast RAM): no chunky detour */
        planar_blit(s->bm, sx, sy, d->bm, dx, dy, w, h, mt, mask);
        return;
    }
    if (!s->pix && d->bpp <= 1)           /* only the source's planes */
        mask &= src_planes(s);
    same = (s->pix && s->pix == d->pix) || (!s->pix && s->bm == d->bm);

    /* the common case, as 1.0 did it: a copy inside one bitmap in VRAM
     * (ScrollRaster, a window dragged on the screen) straight to the
     * board's copy hook - through the checks below it was 4-6% slower */
    if (copy && s->p && s->p == d->p && (mask == 0xff || d->bpp >= 2) && w * h > 256 &&
        blit_vram(s->p, sx, sy, dx, dy, w, h))
        return;

    /* "Clear" (0x00) and "set" (0xF0) don't look at the source: a fill with
     * pen 0 or the all-ones pen, on the blitter where there is one. Layers
     * clears every area a closing or moving window uncovers this way; in
     * true colour the general path below (both bitmaps read back as pens,
     * a palette search per pixel) took seconds per window and starved the
     * rest of the system - SysSpeed's Intuition test looked like a hang. */
    if (d->p && ((mt & 0xf0) == 0x00 || (mt & 0xf0) == 0xf0)) {
        fill(d->p, dx, dy, dx + w - 1, dy + h - 1, (mt & 0xf0) ? 0xff : 0, mask, FALSE);
        return;
    }
    /* "Destination" (0xA0) changes nothing. It took the general path: 93 ms
     * for 391x115 pixels on the A4000's ZZ9000, both bitmaps read back. */
    if ((mt & 0xf0) == 0xa0)
        return;

    /* Other minterms between two bitmaps in the board's VRAM: the board's
     * rop. Layers swaps a dragged smart-refresh window with its backing
     * store by three XOR blits of the whole window; on the CPU (both
     * bitmaps read back from VRAM) that was 1.9 s per drag step for a
     * 700x450 browser window on the P96 path, 0.12 s under Picasso96.
     * Bitwise on the pixel data, as the CPU paths below are too (direct
     * colour ignores the plane mask there as well). */
    if (!copy && s->pix && d->pix && s->p && d->p && s->bpp == d->bpp && s->fmt == d->fmt &&
        (mask == 0xff || d->bpp >= 2) && w * h > 64 &&
        pbm_hw_rop(s->p, d->p, sx, sy, dx, dy, w, h, mt) == PR_DONE)
        return;

    /* NOT destination (0x50) reads no source: in 24/32-bit it inverts the
     * colour bits, as COMPLEMENT does there, not the nearest pen (a pen
     * source took the path below, the destination read back as pens). */
    if ((mt & 0xf0) == 0x50 && s->bpp <= 1 && d->pix && d->bpp >= 3) {
        for (y = 0; y < h; y++) {
            UBYTE *dp = d->pix + (ULONG)(dy + y) * d->bpr + (ULONG)dx * d->bpp;
            WORD x;
            for (x = 0; x < w; x++, dp += d->bpp)
                pf_put(d->fmt, pf_get(d->fmt, dp) ^ 0xffffff, dp);
        }
        return;
    }

    if (!s->pix && d->p && (d->bpp!=2 || d->penTab)) {
        struct PrismPlanar source = { s->bm, s->rgbTab ? s->rgbTab : d->rgbTab, d->penTab };
        if (pbm_hw_planar(&source,d->p,sx,sy,dx,dy,w,h,mt,mask) != PR_DECLINED)
            return;
    }
    if (s->pix && d->pix && s->bpp == d->bpp && s->fmt == d->fmt && copy &&
        (mask == 0xff || d->bpp >= 2)) {
        /* plain copy, same chunky format */
        ULONG bytes = (ULONG)w * d->bpp;
        if (s->p && d->p && w * h > 64) {
            enum PrismResult res = pbm_copy(s->p,d->p,sx,sy,dx,dy,w,h);
            /* a copy that failed part way can be done again on the CPU
             * unless it overlaps itself (then the source is half moved) */
            if (res == PR_DONE ||
                (res != PR_DECLINED && same && sx < dx + w && dx < sx + w && sy < dy + h && dy < sy + h))
                return;
        }
        if (same && dy == sy && s->p && s->p->inVram) {
            LONG shift = (LONG)(dx - sx) * d->bpp;
            if (shift > -NEAR_BYTES && shift < NEAR_BYTES) {
                shift_rows(d->pix + (ULONG)dy * d->bpr + (ULONG)dx * d->bpp, shift, d->bpr, bytes, h);
                return;
            }
        }
        if (same && dy > sy) {
            for (y = h - 1; y >= 0; y--)
                memmove(d->pix + (ULONG)(dy + y) * d->bpr + dx * d->bpp,
                        s->pix + (ULONG)(sy + y) * s->bpr + sx * s->bpp, bytes);
        } else {
            for (y = 0; y < h; y++)
                memmove(d->pix + (ULONG)(dy + y) * d->bpr + dx * d->bpp,
                        s->pix + (ULONG)(sy + y) * s->bpr + sx * s->bpp, bytes);
        }
        return;
    }

    if (same && dy > sy) { y0 = h - 1; y1 = -1; step = -1; }
    else                 { y0 = 0;     y1 = h;  step = 1;  }

    /* Other minterms between two 24/32-bit bitmaps of one format: bitwise on
     * the pixel data, like the Amiga blitter, Picasso96 and 16-bit here (the
     * plane mask ignored, as at 16 bit). Through pens (below) a 391x115 XOR
     * took 2.3 s on the A4000 and kept only colours that are pens - layers
     * swaps a dragged window with its backing store by such XORs. The
     * source row is copied first: the two may overlap in one bitmap. */
    if (!copy && s->pix && d->pix && s->bpp >= 3 && s->bpp == d->bpp && s->fmt == d->fmt) {
        ULONG bytes = (ULONG)w * d->bpp;
        for (y = y0; y != y1; y += step) {
            UBYTE *dp = d->pix + (ULONG)(dy + y) * d->bpr + (ULONG)dx * d->bpp;
            const UBYTE *sp = s->pix + (ULONG)(sy + y) * s->bpr +
                              (ULONG)sx * s->bpp;
            if (!same) {
                if (!((ULONG)sp & 3) && !((ULONG)dp & 3) && !(bytes & 3))
                    combine32((const ULONG *)sp, (ULONG *)dp, (ULONG *)dp,
                              (WORD)(bytes >> 2), mt);
                else
                    combine2(sp, dp, dp, (WORD)bytes, mt);
            } else {
                CopyMem((APTR)sp, rgbRow, bytes);
                if (!((ULONG)dp & 3) && !(bytes & 3))
                    combine32((const ULONG *)rgbRow, (ULONG *)dp, (ULONG *)dp,
                              (WORD)(bytes >> 2), mt);
                else
                    combine2((const UBYTE *)rgbRow, dp, dp, (WORD)bytes, mt);
            }
        }
        return;
    }

    /* Copies between direct-colour formats that differ or involve 24/32-bit,
     * and direct colour into pens: convert through 0x00RRGGBB (pens via the
     * palette, the nearest pen going back). Other minterms from pens into
     * 24/32-bit work on pens, below. */
    if (((d->bpp >= 3 || s->bpp >= 3) && copy) ||
        (s->bpp == 2 && d->bpp == 2 && s->fmt != d->fmt) || (s->bpp >= 2 && d->bpp <= 1)) {
        const ULONG *ptab = s->rgbTab ? s->rgbTab : d->rgbTab;
        if (s->bpp <= 1 && d->bpp >= 3) {
            /* pens (planar or chunky) into true colour: each pen's pixel
             * bytes worked out once per blit. The plane mask selects
             * source planes: the others come out 0, as true colour has no
             * destination pen to keep them from. */
            static UBYTE penPx[256][4], penOk[256];
            static ULONG penL[256];
            UBYTE b = d->bpp;
            memset(penOk, 0, sizeof(penOk));
            if (b == 4) {
                /* 32-bit: one long per pixel, straight into the bitmap (no
                 * staging row, no second pass over the bus) */
                for (y = y0; y != y1; y += step) {
                    ULONG *dl = (ULONG *)(d->pix + (ULONG)(dy + y) * d->bpr) + dx;
                    WORD x;
                    surf_read(s, sx, sy + y, w, rowA);
                    for (x = 0; x < w; x++) {
                        UBYTE pen = rowA[x] & mask;
                        if (!penOk[pen]) {
                            pf_put(d->fmt, pen_rgb(ptab, pen), (UBYTE *)&penL[pen]);
                            penOk[pen] = 1;
                        }
                        *dl++ = penL[pen];
                    }
                }
                return;
            }
            for (y = y0; y != y1; y += step) {
                UBYTE *dp = rowW;
                WORD x;
                surf_read(s, sx, sy + y, w, rowA);
                for (x = 0; x < w; x++, dp += b) {
                    UBYTE pen = rowA[x] & mask, *e = penPx[pen];
                    if (!penOk[pen]) {
                        pf_put(d->fmt, pen_rgb(ptab, pen), e);
                        penOk[pen] = 1;
                    }
                    dp[0] = e[0]; dp[1] = e[1]; dp[2] = e[2];
                    if (b == 4) dp[3] = e[3];
                }
                CopyMem(rowW, d->pix + (ULONG)(dy + y) * d->bpr + (ULONG)dx * b, (ULONG)w * b);
            }
            return;
        }
        for (y = y0; y != y1; y += step) {
            WORD x;
            surf_rgb(s, sx, sy + y, w, rgbRow, ptab);
            if (d->bpp >= 2) {
                UBYTE *dp = rowW;
                for (x = 0; x < w; x++, dp += d->bpp)
                    pf_put(d->fmt, rgbRow[x], dp);
                CopyMem(rowW, d->pix + (ULONG)(dy + y) * d->bpr + (ULONG)dx * d->bpp,
                        (ULONG)w * d->bpp);
            } else {
                if (d->rgbTab) {
                    for (x = 0; x < w; x++)
                        rowA[x] = pen_nearest(d->rgbTab, rgbRow[x]);
                } else {
                    /* into a plain planar bitmap, which has no colours of its
                     * own: the source's pens (its own palette, read back
                     * exactly). The nearest pen in a missing table was pen 0
                     * for every pixel - a 16-bit screen copied into an
                     * off-screen planar buffer came out black. */
                    surf_read(s, sx, sy + y, w, rowA);
                }
                if (!copy) {
                    /* other minterms work on pens (XOR, the destination
                     * inverted...): they were applied as a copy */
                    surf_read(d, dx, dy + y, w, rowB);
                    combine2(rowA, rowB, rowC, w, mt);
                    surf_write(d, dx, dy + y, w, rowC, mask);
                } else {
                    surf_write(d, dx, dy + y, w, rowA, mask);
                }
            }
        }
        return;
    }

    if (d->bpp == 2) {
        /* Into 16-bit. Minterms mean pens: "clear" (0x00) is pen 0, "set"
         * (0xF0) the all-ones pen; with a pen source the other minterms
         * combine pens (the destination read back as pens) and the result
         * goes through the pen table. 16-bit to 16-bit copies raw. */
        UBYTE hi = mt & 0xf0;
        for (y = y0; y != y1; y += step) {
            UWORD *drow = (UWORD *)(d->pix + (ULONG)(dy + y) * d->bpr) + dx;
            WORD x;
            if (hi == 0x00 || hi == 0xf0) {
                UWORD v = d->penTab ? d->penTab[hi ? mask : 0] : 0;
                for (x = 0; x < w; x++) drow[x] = v;
            } else if (copy && s->bpp <= 1 && mask != 0xff) {
                /* pens through the plane mask, as into true colour */
                surf_read(s, sx, sy + y, w, rowA);
                for (x = 0; x < w; x++)
                    drow[x] = d->penTab ? d->penTab[rowA[x] & mask] : 0;
            } else if (copy) {
                surf_read16(s, sx, sy + y, w, drow, d->penTab, d->fmt);
            } else if (s->bpp != 2) {
                surf_read(s, sx, sy + y, w, rowA);
                surf_read(d, dx, dy + y, w, rowB);
                combine2(rowA, rowB, rowC, w, mt);
                for (x = 0; x < w; x++)
                    drow[x] = d->penTab ? d->penTab[(rowC[x] & mask) | (rowB[x] & ~mask)] : 0;
            } else {
                surf_read16(s, sx, sy + y, w, wA, d->penTab, d->fmt);
                CopyMem(drow, wB, w * 2);
                combine16(wA, wB, drow, w, mt);
            }
        }
        return;
    }
    if (copy && !s->pix && d->bpp == 1 && mask == 0xff) {
        /* planar image into pens (icons, gadget imagery): convert straight
         * into the destination rows */
        if (planar_block(s->bm, sx, sy, w, h, d->pix + (ULONG)dy * d->bpr + dx, d->bpr))
            return;
        for (y = y0; y != y1; y += step)
            planar_read(s->bm, sx, sy + y, w, d->pix + (ULONG)(dy + y) * d->bpr + dx);
        return;
    }
    for (y = y0; y != y1; y += step) {
        surf_read(s, sx, sy + y, w, rowA);
        if (copy) {
            surf_write(d, dx, dy + y, w, rowA, mask);
        } else {
            surf_read(d, dx, dy + y, w, rowB);
            combine2(rowA, rowB, rowC, w, mt);
            if (d->bpp >= 3 && mask != 0xff) {
                /* true colour is written whole: the planes outside the
                 * mask keep the destination's pen here, as at 16 bit */
                WORD x;
                for (x = 0; x < w; x++)
                    rowC[x] = (rowC[x] & mask) | (rowB[x] & ~mask);
            }
            surf_write(d, dx, dy + y, w, rowC, mask);
        }
    }
}

/* ---- pixels --------------------------------------------------------- */

/* What a pen becomes in this bitmap. */
static inline ULONG pixval(struct PBitMap *p, UBYTE pen)
{
    return (p->bpp == 2 && p->penTab) ? p->penTab[pen] : pen;
}

/* Pixel rule for a "template" bit under the RastPort's draw mode.
 * Returns 0 = leave, 1 = set to pen, 2 = complement. */
static UBYTE rule(UBYTE dm, BOOL bit, UBYTE fg, UBYTE bg, UBYTE *pen)
{
    if (dm & INVERSVID)
        bit = !bit;
    /* with JAM2 as well the ROM inverts under the clear bits too (its
     * minterm is "picture inverted", whatever the pattern or the letters) */
    if (dm & COMPLEMENT)
        return (bit || (dm & JAM2)) ? 2 : 0;
    if (bit) { *pen = fg; return 1; }
    if (dm & JAM2) { *pen = bg; return 1; }
    return 0;
}

/* Apply a rule to pixel x of a row. Pens respect the write mask; RGB
 * pixels are all or nothing and complement inverts the colour. */
static inline void put_px(struct PBitMap *p, UBYTE *row, WORD x, UBYTE op, UBYTE pen,
                          UBYTE mask)
{
    if (!op || !mask)
        return;
    if (p->bpp == 2) {
        UWORD *w = (UWORD *)row + x;
        if (op == 1) *w = pixval(p, pen);
        else         *w ^= 0xffff;
    } else if (p->bpp >= 3) {
        UBYTE *d = row + (ULONG)x * p->bpp;
        pf_put(p->fmt, op == 1 ? pen_rgb(p->rgbTab, pen) : pf_get(p->fmt, d) ^ 0xffffff, d);
    } else if (op == 1) {
        /* a full mask needs no read of the old pixel (slow over Zorro) */
        row[x] = (mask == 0xff) ? pen : (UBYTE)((row[x] & ~mask) | (pen & mask));
    } else {
        row[x] ^= mask;
    }
}

/* ---- VRAM writers ---------------------------------------------------
 * Zorro II is 16 bits wide and every bus cycle costs about the same
 * (~0.8 us on the A2000), so words and longs beat bytes. */

static inline __attribute__((always_inline)) void vset8(UBYTE *q, UBYTE c, ULONG c4, LONG n)
{
    if (n >= 3) {
        if ((ULONG)q & 1) { *q++ = c; n--; }
        for (; n >= 4; n -= 4, q += 4) *(ULONG *)q = c4;
        if (n >= 2) { *(UWORD *)q = (UWORD)c4; q += 2; n -= 2; }
    }
    while (n-- > 0)
        *q++ = c;
}

/* vset8 for the line loops: the colour only as the long (one value less to
 * keep in a register), and the end of the run handed back */
static inline __attribute__((always_inline)) UBYTE *vrun8(UBYTE *q, ULONG c4, LONG n)
{
    if (n >= 3) {
        if ((ULONG)q & 1) { *q++ = (UBYTE)c4; n--; }
        if (n >= 4) {
            /* the longs as move.l (a0)+ / dbra, in so many words: from C
             * the compiler indexed every store (a 130-pixel run 8% slower
             * on the 68030) */
            WORD k = (WORD)(n >> 2) - 1;
            __asm__ volatile ("1:\tmove.l %2,(%0)+\n\tdbra %1,1b"
                              : "+a" (q), "+d" (k) : "d" (c4) : "cc", "memory");
            n &= 3;
        }
        if (n >= 2) { *(UWORD *)q = (UWORD)c4; q += 2; n -= 2; }
    }
    for (; n > 0; n--)
        *q++ = (UBYTE)c4;
    return q;
}

static inline __attribute__((always_inline)) void vset16(UWORD *q, UWORD c, ULONG c2, LONG n)
{
    for (; n >= 2; n -= 2, q += 2) *(ULONG *)q = c2;
    if (n) *q = c;
}

/* n bytes from fast RAM into VRAM */
static inline __attribute__((always_inline)) void vcopy(UBYTE *d, const UBYTE *src, LONG n)
{
    if (((ULONG)d & 1) && n) { *d++ = *src++; n--; }
    for (; n >= 4; n -= 4, d += 4, src += 4) *(ULONG *)d = *(const ULONG *)src;
    if (n >= 2) { *(UWORD *)d = *(const UWORD *)src; d += 2; src += 2; n -= 2; }
    if (n) *d = *src;
}

/* ---- solid fills ---------------------------------------------------- */

/* 24- and 32-bit fills (fill below), out of line: inlined there they made
 * every 8- and 16-bit fill save twice the registers - a third of fill()'s
 * time on the 68030, measured 2026-10-09. */
static void __attribute__((noinline)) fill_rgb(struct PBitMap *p, WORD x0, WORD y0, WORD x1,
                                              WORD y1, WORD w, UBYTE pen, BOOL xor)
{
    WORD x, y;
    {
        UBYTE px[4] = { 0, 0, 0, 0 }, b = p->bpp;
        UBYTE *r;
        pf_put(p->fmt, pen_rgb(p->rgbTab, pen), px);
        if (xor) {
            if (pbm_invert(p, x0, y0, w, y1 - y0 + 1))
                return;
            for (y = y0; y <= y1; y++)
                for (x = 0, r = p->pix + (ULONG)y * p->bpr + (ULONG)x0 * b; x < w; x++, r += b)
                    pf_put(p->fmt, pf_get(p->fmt, r) ^ 0xffffff, r);
            return;
        }
        /* These fills overwrite their pixels, so a stopped partial blit
         * can finish on the CPU. The same applies to the solid row below. */
        if (((b == 3) && (p->bd->flags & PBF_BLIT_24)) ||
            ((b == 4) && (p->bd->flags & PBF_BLIT_32))) {
            if (p->inVram && BOARD_CAN(p->bd, fill) &&
                w * (y1 - y0 + 1) >= 12 &&
                pbm_fill(p, b, x0, y0, w, y1 - y0 + 1,
                         b == 3 ?
                         ((ULONG)px[0] << 16) | ((ULONG)px[1] << 8) | px[2] :
                         ((ULONG)px[0] << 24) | ((ULONG)px[1] << 16) |
                         ((ULONG)px[2] << 8) | px[3]) == PR_DONE)
                return;
        }
        /* a grey (all bytes equal) fills as bytes on the blitter */
        if (px[0] == px[1] && px[1] == px[2] && (b == 3 || px[2] == px[3]) &&
            p->inVram && BOARD_CAN(p->bd, fill) && w * (y1 - y0 + 1) > 64) {
            if (pbm_fill(p, 1, x0 * b, y0, w * b, y1 - y0 + 1, px[0]) == PR_DONE) return;
        }
        for (x = 0, r = rowW; x < w; x++, r += b) {
            r[0] = px[0]; r[1] = px[1]; r[2] = px[2];
            if (b == 4) r[3] = px[3];
        }
        if (p->inVram && BOARD_CAN(p->bd, copy) && w * (y1 - y0 + 1) > 256) {
            /* no colour expansion at 24 bits on the 5426/28: write the
             * first row, then let the blitter double it down (1, 2, 4...
             * rows per copy) */
            WORD h = y1 - y0 + 1, done = 1, k;
            vcopy(p->pix + (ULONG)y0 * p->bpr + (ULONG)x0 * b, rowW, (LONG)w * b);
            while (done < h) {
                k = (done < h - done) ? done : h - done;
                enum PrismResult result = pbm_copy(p,p,x0,y0,x0,y0+done,w,k);
                if (result != PR_DONE) {
                    WORD row;
                    for (row=0; row<k; row++)
                        vcopy(p->pix+(ULONG)(y0+done+row)*p->bpr+(ULONG)x0*b,
                              rowW,(LONG)w*b);
                }
                done += k;
            }
            return;
        }
        for (y = y0; y <= y1; y++)
            vcopy(p->pix + (ULONG)y * p->bpr + (ULONG)x0 * b, rowW, (LONG)w * b);
    }
}

/* Fill a bitmap-coordinate rectangle: dst = pen (xor = FALSE) or
 * complement (xor = TRUE). Caller holds lock. */
static void fill(struct PBitMap *p, WORD x0, WORD y0, WORD x1, WORD y1,
                 UBYTE pen, UBYTE mask, BOOL xor)
{
    WORD x, y, w;

    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= p->w) x1 = p->w - 1;
    if (y1 >= p->h) y1 = p->h - 1;
    if (x1 < x0 || y1 < y0 || !mask)
        return;
    w = x1 - x0 + 1;
    if (p->bpp >= 3) {
        fill_rgb(p, x0, y0, x1, y1, w, pen, xor);
        return;
    }
    /* the common case, as 1.0 did it: straight to the board's fill hook
     * (pbm_fill's checks, with the limits known to fit for the bitmap) */
    if (!xor && (mask == 0xff || p->bpp == 2) && p->blitFits && HW_OK(p) && p->bd->fillRect &&
        w * (y1 - y0 + 1) >= 12) {
        p->bd->fillRect(p->bd, p->vramOff, p->bpr, p->bpp, x0, y0, w, y1 - y0 + 1, pixval(p, pen));
        if (hw_direct(p->bd) == PR_DONE)
            return;
    } else if (!xor && (mask == 0xff || p->bpp == 2) && p->inVram && BOARD_CAN(p->bd, fill) &&
        w * (y1 - y0 + 1) >= 12) {
        /* (the general path: inlined, pbm_fill's own short cut made this
         * frame 68 bytes bigger, on the caller's stack) */
        if (pbm_hw_fill(p, p->bpp, x0, y0, w, y1 - y0 + 1,
                        pixval(p, pen)) == PR_DONE) return;
    } else if (xor && (mask == 0xff || p->bpp == 2) && pbm_invert(p, x0, y0, w, y1 - y0 + 1)) {
        return;
    }
    if (p->bpp == 2) {
        UWORD v = pixval(p, pen);
        for (y = y0; y <= y1; y++) {
            UWORD *row = (UWORD *)(p->pix + (ULONG)y * p->bpr) + x0;
            if (xor) for (x = 0; x < w; x++) row[x] ^= 0xffff;
            else     for (x = 0; x < w; x++) row[x] = v;
        }
        return;
    }
    for (y = y0; y <= y1; y++) {
        UBYTE *row = p->pix + (ULONG)y * p->bpr + x0;
        if (xor)
            for (x = 0; x < w; x++) row[x] ^= mask;
        else if (mask == 0xff)
            vset8(row, pen, pen * 0x01010101UL, w);
        else
            for (x = 0; x < w; x++) row[x] = (row[x] & ~mask) | (pen & mask);
    }
}

void pbm_fill_pen(struct PBitMap *p, UBYTE pen)
{
    fill(p, 0, 0, p->w - 1, p->h - 1, pen, 0xff, FALSE);
}

/* ---- RastPort clipping --------------------------------------------- */

/* pixels an operation may cover and still count as "quick" (draw_lock):
 * the blitter does this many in well under a millisecond */
#define QUICK_AREA 8192

/* rect_cb and clip_rp are declared in prismint.h (cgx.c uses them) */

/* The PBitMap whose drawing through this RastPort is ours, or NULL. Pen
 * drawing goes to 8- and 16-bit bitmaps, and to 24/32-bit ones that have
 * a screen's colours; a 24/32-bit image buffer without them
 * (cybergraphics.library) is left to graphics.library's dummy. */
static __attribute__((noinline)) struct PBitMap *rp_pbm(struct RastPort *rp)   /* (inlined twice, it took
                                     h_ClipBlit's frame over tests/stack_audit.sh's budget) */
{
    struct PBitMap *p;
    return rp && rp->BitMap && (p = pbm_get(rp->BitMap)) && (p->bpp <= 2 || p->rgbTab) ? p : NULL;
}

/* Is this RastPort's drawing ours? */
static BOOL rp_is_prism(struct RastPort *rp)
{
    return rp_pbm(rp) != NULL;
}

/* ---- planar bitmaps outside chip RAM --------------------------------
 *
 * The Amiga's blitter only reaches chip RAM, and graphics.library draws
 * into planar bitmaps with it. Programs that know an RTG system is running
 * (they find cybergraphics.library) keep work bitmaps in fast RAM anyway,
 * because the RTG systems they were written for draw into those with the
 * CPU. Left to the ROM, such a call draws nothing where it should and
 * scribbles over chip RAM at the same address modulo 2 MB instead - found
 * with PeterK's icon.library 51.4 on the A2000: classic icons came out
 * blank (their masks, built with Draw/BltPattern/BltBitMap in fast RAM,
 * stayed empty) and the machine crashed some time later.
 *
 * So Prism takes those calls. The stubs send any RastPort whose bitmap's
 * first plane lies above chip RAM to the handlers (chipTop), and the
 * handlers run on a chunky copy: the rows a call touches are converted in
 * as the clipper reaches them and written back to the planes when the
 * call is done. One copy exists at a time, under Prism's lock.
 */
ULONG chipTop;                           /* SysBase->MaxLocMem (prismd.c)  */
static struct PBitMap *shadow;           /* the chunky copy                */
static struct BitMap *shadowOf;          /* planar bitmap it stands in for */
static UBYTE shadowRows[MAXW / 8];       /* rows converted in so far       */

BOOL bm_foreign(const struct BitMap *bm)
{
    return bm && !(bm->Flags & BMF_PRISM) && bm->Planes[0] &&
           bm->Planes[0] != (PLANEPTR)-1 && (ULONG)bm->Planes[0] >= chipTop &&
           bm->Depth >= 1 && bm->Depth <= 8 && bm->BytesPerRow && bm->Rows &&
           (ULONG)plane_row(bm) * 8 <= MAXW && bm->Rows <= MAXW;
}

/* Rows y0..y1 of the copy are about to be used: bring them in. */
static void shadow_load(struct PBitMap *p, WORD y0, WORD y1)
{
    WORD y;
    if (p != shadow || !shadowOf)
        return;
    if (y0 < 0) y0 = 0;
    if (y1 >= p->h) y1 = p->h - 1;
    for (y = y0; y <= y1; y++)
        if (!(shadowRows[y >> 3] & (1 << (y & 7)))) {
            planar_read(shadowOf, 0, y, p->w, p->pix + (ULONG)y * p->bpr);
            shadowRows[y >> 3] |= 1 << (y & 7);
        }
}

/* Run a handler on a RastPort whose bitmap is planar and not in chip RAM. */
static LONG foreign(LONG (*h)(struct Regs *), struct Regs *r, struct RastPort *rp)
{
    struct BitMap *bm = rp->BitMap;
    struct Layer *L = rp->Layer;
    UWORD w = plane_row(bm) * 8, hgt = bm->Rows;
    struct Surf d;
    LONG res;
    WORD y;

    /* layer first, then the lock: the order every drawing path uses
     * (the handler below locks the layer again inside the lock) */
    if (L) LockLayerRom(L);
    LOCK();
    if (shadowOf) {                      /* a handler calling a handler */
        UNLOCK();
        if (L) UnlockLayerRom(L);
        return 0;
    }
    if (!shadow || shadow->w != w || shadow->h != hgt) {
        if (shadow)
            pbm_free(shadow);
        shadow = pbm_new(&cards[0], w, hgt, 8, PF_CLUT8, NULL, FALSE, FALSE);   /* fast RAM */
    }
    if (!shadow) {
        UNLOCK();
        if (L) UnlockLayerRom(L);
        return 0;
    }
    shadow->depth = bm->Depth;
    shadow->bm->Depth = bm->Depth;
    memset(shadowRows, 0, (hgt + 7) >> 3);
    shadowOf = bm;
    rp->BitMap = shadow->bm;
    res = h(r);
    rp->BitMap = bm;
    shadowOf = NULL;
    surf_of(bm, &d);
    for (y = 0; y < hgt; y++)
        if (shadowRows[y >> 3] & (1 << (y & 7)))
            surf_write(&d, 0, y, w, shadow->pix + (ULONG)y * shadow->bpr, 0xff);
    UNLOCK();
    if (L) UnlockLayerRom(L);
    return res;
}

/* PrismD is quitting: let go of the shadow (nothing draws any more). */
void render_quit(void)
{
    LOCK();
    if (shadow) {
        pbm_free(shadow);
        shadow = NULL;
    }
    UNLOCK();
}

#define FOREIGN(fn, reg) do { \
        struct RastPort *frp_ = (struct RastPort *)r->a[reg]; \
        if (frp_ && frp_->BitMap && !(frp_->BitMap->Flags & BMF_PRISM) && \
            bm_foreign(frp_->BitMap)) return foreign(fn, r, frp_); \
    } while (0)

/* A semaphore nobody else holds: free, or owned by this task. */
static inline BOOL sem_ours(const struct SignalSemaphore *s, const struct Task *me)
{
    return s->ss_QueueCount == -1 || s->ss_Owner == me;
}

/* Locking for a drawing call. The full way is the layer's semaphore, then
 * Prism's (always in that order: callers such as Intuition often hold the
 * layer already) - 24 us on a 50 MHz 68030. A short operation (`quick`)
 * instead stays in Forbid() when neither is held by another task: nothing
 * can change the layer or use the card until Permit(), for a tenth of the
 * cost. Callbacks never wait, so the Forbid() holds. Returns TRUE if the
 * quick way was taken; hand that to draw_unlock(). */
/* Forbid() and Permit() without the calls (half a microsecond each on the
 * A4000's 68060, most of a pixel): Forbid is one increment, and Permit only
 * has work to do when the count drops below zero with a task switch
 * pending (SysFlags bit 15) - then the real pair does it. */
#define QUICK_FORBID()  (SysBase->TDNestCnt++)
#define QUICK_PERMIT()  do { \
        if (--SysBase->TDNestCnt < 0 && SysBase->IDNestCnt < 0 && \
            (SysBase->SysFlags & 0x8000)) { Forbid(); Permit(); } } while (0)

/* The drawing will touch p (bitmap coordinates, inclusive; p NULL: who
 * knows): the software pointer leaves only if it is in the way, so drawing
 * elsewhere on the screen does not make it disappear. */
static inline BOOL draw_lock(struct Layer *L, BOOL quick, struct PBitMap *p,
                             WORD x0, WORD y0, WORD x1, WORD y1)
{
    if (quick) {
        const struct Task *me = SysBase->ThisTask;
        QUICK_FORBID();
        if ((!L || sem_ours(&L->Lock, me)) && sem_ours(&lock, me)) {
            prismActivity++;             /* the compositor and the pointer watch it */
            pixelGen++;
            if (p) p->modified = prismActivity;
            SW_CLEAR(p, x0, y0, x1, y1);
            return TRUE;
        }
        QUICK_PERMIT();
    }
    if (L) LockLayerRom(L);
    ObtainSemaphore(&lock);
    prismActivity++;
    pixelGen++;
    if (p) p->modified = prismActivity;
    SW_CLEAR(p, x0, y0, x1, y1);
    return FALSE;
}

static inline void draw_unlock(struct Layer *L, BOOL forbidden)
{
    if (forbidden) {
        if (swBack && !lock.ss_NestCount)  /* drew under Forbid with the lock free */
            sw_back();
        QUICK_PERMIT();
    } else {
        UNLOCK();
        if (L) UnlockLayerRom(L);
        if (pointerPending)              /* a pointer move waited for us */
            pointer_catchup();
    }
}

void clip_rp(struct RastPort *rp, WORD x0, WORD y0, WORD x1, WORD y1,
                    rect_cb cb, void *ctx)
{
    clip_rp_q(rp, x0, y0, x1, y1, cb, ctx, FALSE);
}

void clip_rp_q(struct RastPort *rp, WORD x0, WORD y0, WORD x1, WORD y1,
               rect_cb cb, void *ctx, BOOL quick)
{
    struct Layer *L = rp->Layer;
    struct PBitMap *p;
    struct ClipRect *cr;
    WORD lx, ly;
    BOOL fb;

    if (x1 < x0 || y1 < y0)
        return;
    if (!L) {
        if (!(p = pbm_get(rp->BitMap)))
            return;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 >= p->w) x1 = p->w - 1;
        if (y1 >= p->h) y1 = p->h - 1;
        if (x0 <= x1 && y0 <= y1) {
            fb = draw_lock(NULL, quick, p, x0, y0, x1, y1);
            shadow_load(p, y0, y1);
            cb(p, x0, y0, x1, y1, 0, 0, ctx);
            draw_unlock(NULL, fb);
        }
        return;
    }

    lx = L->bounds.MinX - L->Scroll_X;
    ly = L->bounds.MinY - L->Scroll_Y;
    p = pbm_get(rp->BitMap);             /* once: the ClipRects share it */
    fb = draw_lock(L, quick, p, x0 + lx, y0 + ly, x1 + lx, y1 + ly);
    for (cr = L->ClipRect; cr; cr = cr->Next) {
        WORD sx0 = x0 + lx, sy0 = y0 + ly, sx1 = x1 + lx, sy1 = y1 + ly;
        WORD ox, oy;

        if (sx0 < cr->bounds.MinX) sx0 = cr->bounds.MinX;
        if (sy0 < cr->bounds.MinY) sy0 = cr->bounds.MinY;
        if (sx1 > cr->bounds.MaxX) sx1 = cr->bounds.MaxX;
        if (sy1 > cr->bounds.MaxY) sy1 = cr->bounds.MaxY;
        if (sx0 > sx1 || sy0 > sy1)
            continue;
        if (!cr->obscured) {
            if (p) {
                shadow_load(p, sy0, sy1);
                cb(p, sx0, sy0, sx1, sy1, lx, ly, ctx);
            }
        } else if (cr->BitMap) {
            struct PBitMap *bp;
            /* backing store: its x origin is the ClipRect's 16-pixel
             * aligned left edge */
            WORD bx = cr->bounds.MinX & ~15;
            ox = lx - bx;
            oy = ly - cr->bounds.MinY;
            if ((bp = pbm_get(cr->BitMap))) {
                bp->modified = prismActivity;
                cb(bp, sx0 - bx, sy0 - cr->bounds.MinY, sx1 - bx, sy1 - cr->bounds.MinY,
                   ox, oy, ctx);
            } else {
                static BOOL told;
                if (!told) { told = TRUE; dbg("render: planar backing store skipped\n"); }
            }
        }
        /* else: simple refresh, hidden - nothing to draw */
    }
    draw_unlock(L, fb);
}

/* ---- RectFill / EraseRect / SetRast / BltPattern -------------------- */

struct FillCtx {
    struct RastPort *rp;
    UBYTE mask, dm;
    BOOL  solid;                 /* no area pattern                       */
    const UBYTE *tmask;          /* BltPattern mask plane, or NULL        */
    UWORD tmaskBPR;
    WORD  tx, ty;                /* rp coords of tmask (0,0)              */
};

static void fill_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                    WORD ox, WORD oy, void *ctx)
{
    struct FillCtx *f = ctx;
    struct RastPort *rp = f->rp;
    UBYTE fg = rp->FgPen, bg = rp->BgPen, pen = 0, op;
    WORD x, y;

    if (f->solid && !f->tmask) {
        op = rule(f->dm, TRUE, fg, bg, &pen);
        if (op == 1)      fill(p, bx0, by0, bx1, by1, pen, f->mask, FALSE);
        else if (op == 2) fill(p, bx0, by0, bx1, by1, 0, f->mask, TRUE);
        return;
    }
    for (y = by0; y <= by1; y++) {
        UBYTE *row = p->pix + (ULONG)y * p->bpr;
        WORD ry = y - oy;
        UWORD pat = 0xffff;
        if (!f->solid) {
            WORD rows = 1 << (rp->AreaPtSz < 0 ? 0 : rp->AreaPtSz);
            pat = rp->AreaPtrn[ry & (rows - 1)];
        }
        for (x = bx0; x <= bx1; x++) {
            WORD rx = x - ox;
            BOOL bit = (pat >> (15 - (rx & 15))) & 1;
            if (f->tmask) {
                WORD mx = rx - f->tx, my = ry - f->ty;
                if (!(f->tmask[(ULONG)my * f->tmaskBPR + (mx >> 3)] & (0x80 >> (mx & 7))))
                    continue;
            }
            op = rule(f->dm, bit, fg, bg, &pen);
            put_px(p, row, x, op, pen, f->mask);
        }
    }
}

/* h_RectFill's solid case: the foreground pen, the RastPort's write mask */
static void solid_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                     WORD ox, WORD oy, void *ctx)
{
    const struct RastPort *rp = ctx;
    fill(p, bx0, by0, bx1, by1, rp->FgPen, rp->Mask, FALSE);
}

void blt_template(struct RastPort *rp, const UBYTE *src, WORD srcBit, WORD srcMod,
                  WORD x, WORD y, WORD w, WORD h);
static BOOL rectfill_pattern(struct RastPort *rp, struct FillCtx *f, WORD x0, WORD y0, WORD x1, WORD y1,
                             WORD rows, WORD band, WORD words);

static void do_rectfill(struct RastPort *rp, WORD x0, WORD y0, WORD x1, WORD y1,
                        const UBYTE *tmask, UWORD tbpr)
{
    struct FillCtx f;
    f.rp = rp;
    f.mask = rp->Mask;
    f.dm = rp->DrawMode;
    f.solid = (rp->AreaPtrn == NULL);
    f.tmask = tmask;
    f.tmaskBPR = tbpr;
    f.tx = x0;
    f.ty = y0;
    /* Under JAM2 | COMPLEMENT a fill inverts the whole area: the pattern
     * and INVERSVID decide something only with JAM1. A template differs,
     * inverting just its set bits, so this must not go to blt_template. */
    if ((f.dm & (JAM2 | COMPLEMENT)) == (JAM2 | COMPLEMENT)) {
        f.solid = TRUE;
        f.dm = COMPLEMENT;
    }
    /* An area pattern with no mask is a 1-bit template: the pattern's
     * rows, repeated across and down. It goes the way text does - whole
     * rows, on the blitter where the board has one - in bands of a few
     * pattern heights. Pixel by pixel into VRAM (below) P96Speed measured
     * 5 patterned fills a second against 4,500 plain ones. The pattern is
     * anchored at the RastPort's origin, 16 pixels wide. */
    if (!f.solid && !tmask && rp->AreaPtSz >= 0 && rp->AreaPtSz <= 8 && x1 >= x0 && y1 >= y0) {
        WORD rows = 1 << rp->AreaPtSz, w = x1 - x0 + 1, h = y1 - y0 + 1;
        WORD words = (w + 15) >> 4, band = rows, j, k, y;
        UWORD sh = x0 & 15;
        UWORD *t;
        while (band < 32 && band < h)
            band <<= 1;
        /* a board with a pattern operation: one clip pass, no template */
        if (rectfill_pattern(rp, &f, x0, y0, x1, y1, rows, band, words))
            return;
        if ((t = AllocVec((ULONG)words * 2 * band, MEMF_ANY))) {
            for (j = 0; j < band; j++) {
                UWORD pat = rp->AreaPtrn[(y0 + j) & (rows - 1)];
                if (sh)                 /* rotated: the template starts at bit 0 */
                    pat = (UWORD)((pat << sh) | (pat >> (16 - sh)));
                for (k = 0; k < words; k++)
                    t[(LONG)j * words + k] = pat;
            }
            for (y = y0; y <= y1; y += band)
                blt_template(rp, (const UBYTE *)t, 0, words * 2, x0, y, w,
                             (y1 - y + 1 < band) ? y1 - y + 1 : band);
            FreeVec(t);
            return;
        }
    }
    clip_rp_q(rp, x0, y0, x1, y1, fill_cb, &f,
              (LONG)(x1 - x0 + 1) * (y1 - y0 + 1) <= QUICK_AREA);
}

/* RectFill(rp a1, xmin d0, ymin d1, xmax d2, ymax d3) */
LONG h_RectFill(struct Regs *r)
{
    TRACE("RectFill");
    FOREIGN(h_RectFill, 1);
    struct RastPort *rp = (struct RastPort *)r->a[1];
#ifdef PRISM_TRACE
    {
        struct PBitMap *q = rp ? pbm_get(rp->BitMap) : NULL;
        dbg("  %d,%d-%d,%d bm %lx layer %lx ptrn %lx dm %u ", RW(0), RW(1), RW(2), RW(3),
            rp ? (ULONG)rp->BitMap : 0, rp ? (ULONG)rp->Layer : 0, rp ? (ULONG)rp->AreaPtrn : 0,
            rp ? rp->DrawMode : 0);
        if (q) dbg("prism %ux%u bpp %u vram %u rgbTab %lx\n", q->w, q->h, q->bpp, q->inVram, (ULONG)q->rgbTab);
        else   dbg("not prism: depth %u bpr %u rows %u\n", rp && rp->BitMap ? rp->BitMap->Depth : 0,
                   rp && rp->BitMap ? rp->BitMap->BytesPerRow : 0, rp && rp->BitMap ? rp->BitMap->Rows : 0);
    }
#endif
    if (!rp_is_prism(rp))
        return 0;
    /* A solid fill in the foreground pen (window clears, Workbench, most
     * of what programs do) has nothing to decide per pixel: straight from
     * the ClipRect walk to the fill primitive, without the pattern and
     * draw-mode machinery of do_rectfill. */
    if (!rp->AreaPtrn && !(rp->DrawMode & (COMPLEMENT | INVERSVID)) && RW(2) >= RW(0) && RW(3) >= RW(1)) {
        clip_rp_q(rp, RW(0), RW(1), RW(2), RW(3), solid_cb, rp,
                  (LONG)(RW(2) - RW(0) + 1) * (RW(3) - RW(1) + 1) <= QUICK_AREA);
        return 1;
    }
    do_rectfill(rp, RW(0), RW(1), RW(2), RW(3), NULL, 0);
#ifdef PRISM_TRACE
    dbg("  < RectFill\n");
    if (!rp->Layer && RW(2) == 47 && RW(3) == 47) {
        /* the caller's code after the call, for a disassembler */
        const UWORD *pc = (const UWORD *)((ULONG *)r)[15];
        const UBYTE *px = pbm_get(rp->BitMap)->pix;
        int i;
        dbg("  bm: depth %u bpr %u rows %u flags %02x planes %lx %lx pix %lx\n", rp->BitMap->Depth,
            rp->BitMap->BytesPerRow, rp->BitMap->Rows, rp->BitMap->Flags,
            (ULONG)rp->BitMap->Planes[0], (ULONG)rp->BitMap->Planes[1], (ULONG)px);
        dbg("  pix: %02x %02x %02x %02x %02x %02x %02x %02x\n", px[0], px[1], px[2], px[3], px[4],
            px[5], px[6], px[7]);
        dbg("  regs d0-7 %lx %lx %lx %lx %lx %lx %lx %lx\n", r->d[0], r->d[1], r->d[2], r->d[3], r->d[4],
            r->d[5], r->d[6], r->d[7]);
        dbg("  regs a0-6 %lx %lx %lx %lx %lx %lx %lx\n", r->a[0], r->a[1], r->a[2], r->a[3], r->a[4],
            r->a[5], r->a[6]);
        dbg("  caller %lx:", (ULONG)pc);
        for (i = -40; i < 200; i++) {
            if ((i & 15) == 8) dbg("\n ");
            dbg(" %04x", pc[i]);
        }
        dbg("\n");
    }
#endif
    return 1;
}

/* BltPattern's work on a Prism RastPort */
static void blt_pattern(struct RastPort *rp, const UBYTE *mask, WORD x0, WORD y0, WORD x1, WORD y1, WORD bpr)
{
    if (mask && !rp->AreaPtrn && rp->DrawMode <= JAM2 && x1 >= x0 && y1 >= y0) {
        UBYTE dm = rp->DrawMode;
        rp->DrawMode = JAM1;
        blt_template(rp, mask, 0, bpr, x0, y0, x1 - x0 + 1, y1 - y0 + 1);
        rp->DrawMode = dm;
    } else
        do_rectfill(rp, x0, y0, x1, y1, mask, (UWORD)bpr);
}

/* BltPattern(rp a1, mask a0, xmin d0, ymin d1, xmax d2, ymax d3, maskBPR d4) */
LONG h_BltPattern(struct Regs *r)
{
    TRACE("BltPattern");
    FOREIGN(h_BltPattern, 1);
    struct RastPort *rp = (struct RastPort *)r->a[1];
    if (!rp_is_prism(rp))
        return 0;
    /* A mask and no area pattern is what AreaEnd and Flood send: the mask
     * is a 1-bit template drawn in the foreground pen (JAM1 and JAM2 alike:
     * pixels outside the mask stay), so it goes the way text does - a row
     * at a time, on the blitter where the board has one - not pixel by
     * pixel (SysSpeed's area tests ran at a fifth of the native chipset's
     * speed). */
    /* The mask is what the Amiga's blitter has just drawn (AreaEnd fills
     * the TmpRas with it and calls us straight away); the ROM's BltPattern
     * queues behind that blit, so we have to wait for it. Without this a
     * 68060 read the first rows before they were filled: a few pixels
     * missing under every polygon's top corner, a different few each time
     * (A4000, PrismBench area check). The same goes for every planar
     * source below. */
    if (r->a[0])
        blit_settle();
    blt_pattern(rp, (const UBYTE *)r->a[0], RW(0), RW(1), RW(2), RW(3), (WORD)r->d[4]);
    return 1;
}

/* AreaEnd(rp a1): the mask made here (area.c) instead of by the ROM with
 * the Amiga's blitter in the TmpRas, then BltPattern's work and, with
 * AREAOUTLINE, the outline in the outline pen - the ROM's AreaEnd step for
 * step. A table area.c does not take goes to the ROM untouched. */
LONG h_AreaEnd(struct Regs *r)
{
    static ULONG keep[4096];            /* masks up to 360 x 360 without an allocation */
    static UBYTE keepBusy;
    TRACE("AreaEnd");
    struct RastPort *rp = (struct RastPort *)r->a[1];
    struct AreaInfo *ai;
    const WORD *v;
    const UBYTE *f;
    UBYTE *buf = NULL;
    WORD box[4], n, i, ox, bpr, rows;
    LONG size;

    /* Read from graphics.library 47 (OS 3.2.3); 45 (3.1.4) to 47 have that
     * code byte for byte, 39 and 40 (OS 3.0, 3.1) the same steps in slightly
     * other instructions. Nothing older has been looked at. */
    if (((struct Library *)GfxBase)->lib_Version < 39)
        return 0;
    if (!rp_is_prism(rp) || !(ai = rp->AreaInfo) || !rp->TmpRas || !(n = ai->Count))
        return 0;
    /* an open polygon is closed first, as the ROM does */
    if (ai->FlagPtr[-1] == 0) {
        if (n <= 1)
            return 0;
    } else if (!(n >= 2 && (ai->FlagPtr[-2] & 0x80)) &&
               (ai->VctrPtr[-2] != ai->FirstX || ai->VctrPtr[-1] != ai->FirstY)) {
        if (AreaDraw(rp, ai->FirstX, ai->FirstY) != 0)
            return 0;                   /* table full: the ROM says so */
        n = ai->Count;
    }
    v = ai->VctrTbl;
    f = (const UBYTE *)ai->FlagTbl;
    if (!area_check(v, f, n, box))
        return 0;
    ox = box[0] & ~15;
    bpr = ((box[2] - ox + 32) & ~31) >> 3;        /* the ROM's is a multiple of 2, ours of 4 */
    rows = box[3] - box[1] + 1;
    size = (LONG)bpr * rows;
    if (size <= (LONG)sizeof(keep)) {
        Forbid();
        if (!keepBusy) {
            keepBusy = 1;
            buf = (UBYTE *)keep;
        }
        Permit();
    }
    if (!buf && !(buf = AllocMem(size, MEMF_PUBLIC)))
        return 0;

    area_mask(buf, bpr, rows, v, f, n, ox, box[1], rp->DrawMode == JAM1 && rp->AreaPtSz == 2);
    blt_pattern(rp, buf, ox, box[1], box[2], box[3], bpr);
    if (buf == (UBYTE *)keep)
        keepBusy = 0;
    else
        FreeMem(buf, size);

    if (rp->Flags & AREAOUTLINE) {
        UBYTE fg = rp->FgPen, dm = rp->DrawMode;
        UWORD lp = rp->LinePtrn;
        UWORD *ap = rp->AreaPtrn;
        SetABPenDrMd(rp, rp->AOlPen, rp->BgPen, JAM1);
        rp->AreaPtrn = NULL;
        rp->LinePtrn = 0xffff;
        for (i = 0; i < n; i++) {
            WORD x = v[i * 2], y = v[i * 2 + 1];
            if (f[i] & 0x80) {
                if (f[i] & 4) {
                    WORD cx = (WORD)(x + v[i * 2 + 2]) >> 1, cy = (WORD)(y + v[i * 2 + 3]) >> 1;
                    DrawEllipse(rp, cx, cy, v[i * 2 + 2] - cx, v[i * 2 + 3] - cy);
                }
                i++;
            } else if (f[i] & 4)
                Draw(rp, x, y);
            else
                Move(rp, x, y);
        }
        SetABPenDrMd(rp, fg, rp->BgPen, dm);
        rp->AreaPtrn = ap;
        rp->LinePtrn = lp;
    }
    ai->Count = 0;
    ai->VctrPtr = ai->VctrTbl;
    ai->FlagPtr = ai->FlagTbl;
    r->d[0] = 0;
    return 1;
}

struct PenCtx { UBYTE pen, mask; };

static void pen_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                   WORD ox, WORD oy, void *ctx)
{
    struct PenCtx *c = ctx;
    fill(p, bx0, by0, bx1, by1, c->pen, c->mask, FALSE);
}

/* EraseRect(rp a1, xmin d0, ymin d1, xmax d2, ymax d3): we do the default
 * backfill (pen 0) and "no backfill"; a custom backfill hook goes to the
 * original, whose hook then draws through our other patches. */
LONG h_EraseRect(struct Regs *r)
{
    TRACE("EraseRect");
    FOREIGN(h_EraseRect, 1);
    struct RastPort *rp = (struct RastPort *)r->a[1];
    struct PenCtx c;

    if (!rp_is_prism(rp))
        return 0;
    if (rp->Layer && rp->Layer->BackFill != LAYERS_BACKFILL) {
        if (rp->Layer->BackFill == LAYERS_NOBACKFILL)
            return 1;
        return 0;
    }
    c.pen = 0;
    c.mask = 0xff;
    clip_rp_q(rp, RW(0), RW(1), RW(2), RW(3), pen_cb, &c,
              (LONG)(RW(2) - RW(0) + 1) * (RW(3) - RW(1) + 1) <= QUICK_AREA);
    return 1;
}

/* SetRast(rp a1, pen d0): the whole bitmap, ignoring layers */
LONG h_SetRast(struct Regs *r)
{
    TRACE("SetRast");
    FOREIGN(h_SetRast, 1);
    struct RastPort *rp = (struct RastPort *)r->a[1];
    struct PBitMap *p;
    if (!rp || !(p = pbm_get(rp->BitMap)))
        return 0;
    if (rp->Layer) {
        /* a window's RastPort: only its layer, clipped like any drawing.
         * (Personal Paint clears its title strip this way; filling the
         * whole bitmap wiped its toolbox, its canvas and every requester.) */
        struct PenCtx c;
        struct Layer *L = rp->Layer;
        c.pen = (UBYTE)r->d[0];
        c.mask = 0xff;
        clip_rp(rp, L->Scroll_X, L->Scroll_Y,
                L->Scroll_X + (L->bounds.MaxX - L->bounds.MinX),
                L->Scroll_Y + (L->bounds.MaxY - L->bounds.MinY), pen_cb, &c);
        return 1;
    }
    LOCK();
    shadow_load(p, 0, p->h - 1);
    fill(p, 0, 0, p->w - 1, p->h - 1, (UBYTE)r->d[0], 0xff, FALSE);
    UNLOCK();
    return 1;
}

/* ---- single pixels -------------------------------------------------- */

struct PixCtx { struct RastPort *rp; LONG result; };

static void wpix_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                    WORD ox, WORD oy, void *ctx)
{
    struct PixCtx *c = ctx;
    UBYTE pen = 0, op = rule(c->rp->DrawMode, TRUE, c->rp->FgPen, c->rp->BgPen, &pen);
    put_px(p, p->pix + (ULONG)by0 * p->bpr, bx0, op, pen, c->rp->Mask);
    c->result = 0;
}

static void rpix_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                    WORD ox, WORD oy, void *ctx)
{
    struct PixCtx *c = ctx;
    UBYTE *row = p->pix + (ULONG)by0 * p->bpr;
    c->result = (p->bpp == 2) ? pen_of(p->penTab, ((UWORD *)row)[bx0]) :
                (p->bpp >= 3) ? pen_of_rgb(p->rgbTab, pf_get(p->fmt, row + (ULONG)bx0 * p->bpp)) :
                row[bx0];
}

/* One pixel without the general ClipRect walk: find the ClipRect holding
 * it; a visible one (or no layer) is done here, under the quick lock.
 * FALSE = it sits in backing store: take the general path. */
static BOOL pixel_op(struct RastPort *rp, WORD x, WORD y, rect_cb cb, struct PixCtx *c)
{
    struct Layer *L = rp->Layer;
    struct PBitMap *p = pbm_get(rp->BitMap);
    BOOL fb, done = TRUE;

    if (swOn) {
        WORD px = x + (L ? L->bounds.MinX - L->Scroll_X : 0);
        WORD py = y + (L ? L->bounds.MinY - L->Scroll_Y : 0);
        fb = draw_lock(L, TRUE, p, px, py, px, py);
    } else
        fb = draw_lock(L, TRUE, NULL, 0, 0, 0, 0);
    if (L) {
        struct ClipRect *cr;
        WORD lx = L->bounds.MinX - L->Scroll_X, ly = L->bounds.MinY - L->Scroll_Y;
        x += lx;
        y += ly;
        for (cr = L->ClipRect; cr; cr = cr->Next)
            if (x >= cr->bounds.MinX && x <= cr->bounds.MaxX &&
                y >= cr->bounds.MinY && y <= cr->bounds.MaxY)
                break;
        if (cr) {
            if (cr->obscured)
                done = FALSE;
            else {
                shadow_load(p, y, y);
                cb(p, x, y, x, y, lx, ly, c);
            }
        }
    } else if (x >= 0 && y >= 0 && x < p->w && y < p->h) {
        shadow_load(p, y, y);
        cb(p, x, y, x, y, 0, 0, c);
    }
    draw_unlock(L, fb);
    return done;
}

/* WritePixel's short cut (see stubs.S): pen drawing with a full mask, into
 * a visible part of the layer, with nobody else holding the locks. Returns
 * the result, or 2 to hand the call to h_WritePixel. */
LONG f_WritePixel(struct RastPort *rp, LONG ax, LONG ay)
{
    struct PBitMap *p;
    struct Layer *L;
    const struct Task *me;
    WORD x = ax, y = ay;
    LONG res = -1;

    if ((rp->DrawMode & (COMPLEMENT | INVERSVID)) || rp->Mask != 0xff ||
        !(p = pbm_get(rp->BitMap)) || (p->bpp > 2 && !p->rgbTab))
        return 2;
    L = rp->Layer;
    me = SysBase->ThisTask;
    QUICK_FORBID();
    if ((L && !sem_ours(&L->Lock, me)) || !sem_ours(&lock, me))
        goto pass;
    if (L) {
        struct ClipRect *cr;
        x += L->bounds.MinX - L->Scroll_X;
        y += L->bounds.MinY - L->Scroll_Y;
        for (cr = L->ClipRect; cr; cr = cr->Next)
            if (x >= cr->bounds.MinX && x <= cr->bounds.MaxX &&
                y >= cr->bounds.MinY && y <= cr->bounds.MaxY)
                break;
        if (!cr)
            goto out;
        if (cr->obscured)
            goto pass;
    } else if (x < 0 || y < 0 || x >= p->w || y >= p->h) {
        goto out;
    }
    /* one read of the volatile counter, not two (under QUICK_FORBID) */
    p->modified = prismActivity = prismActivity + 1;
    pixelGen++;
    SW_CLEAR(p, x, y, x, y);
    {
        UBYTE *row = p->pix + (ULONG)y * p->bpr;
        if (p->bpp == 1)
            row[x] = rp->FgPen;
        else if (p->bpp == 2)
            ((UWORD *)row)[x] = pixval(p, rp->FgPen);
        else if (p->bpp == 4) {
            /* one long, not four bytes: each card access is 0.5 us */
            ULONG v;
            pf_put(p->fmt, pen_rgb(p->rgbTab, rp->FgPen), (UBYTE *)&v);
            ((ULONG *)row)[x] = v;
        } else
            pf_put(p->fmt, pen_rgb(p->rgbTab, rp->FgPen), row + (ULONG)x * p->bpp);
        res = 0;
    }
out:
    QUICK_PERMIT();
    return res;
pass:
    QUICK_PERMIT();
    return 2;
}

/* ReadPixel's short cut (see stubs.S), the same way: a visible pixel of an
 * 8-bit bitmap (16-bit pens need the pen table search), the locks free or
 * ours. Returns the pen or -1, or -2 to hand the call to h_ReadPixel. */
LONG f_ReadPixel(struct RastPort *rp, LONG ax, LONG ay)
{
    struct PBitMap *p;
    struct Layer *L;
    const struct Task *me;
    WORD x = ax, y = ay;
    LONG res = -1;

    if (!(p = pbm_get(rp->BitMap)) || p->bpp != 1 || p == shadow)
        return -2;
    L = rp->Layer;
    me = SysBase->ThisTask;
    QUICK_FORBID();
    if ((L && !sem_ours(&L->Lock, me)) || !sem_ours(&lock, me))
        goto pass;
    if (L) {
        struct ClipRect *cr;
        x += L->bounds.MinX - L->Scroll_X;
        y += L->bounds.MinY - L->Scroll_Y;
        for (cr = L->ClipRect; cr; cr = cr->Next)
            if (x >= cr->bounds.MinX && x <= cr->bounds.MaxX &&
                y >= cr->bounds.MinY && y <= cr->bounds.MaxY)
                break;
        if (!cr)
            goto out;
        if (cr->obscured)
            goto pass;
    } else if (x < 0 || y < 0 || x >= p->w || y >= p->h) {
        goto out;
    }
    SW_CLEAR(p, x, y, x, y);                 /* not the software pointer's pixel */
    res = p->pix[(ULONG)y * p->bpr + x];
out:
    QUICK_PERMIT();
    return res;
pass:
    QUICK_PERMIT();
    return -2;
}

/* WritePixel(rp a1, x d0, y d1) -> 0 or -1 */
LONG h_WritePixel(struct Regs *r)
{
    TRACE("WritePixel");
    FOREIGN(h_WritePixel, 1);
    struct PixCtx c;
    c.rp = (struct RastPort *)r->a[1];
    if (!rp_is_prism(c.rp))
        return 0;
    c.result = -1;
    if (!pixel_op(c.rp, RW(0), RW(1), wpix_cb, &c))
        clip_rp(c.rp, RW(0), RW(1), RW(0), RW(1), wpix_cb, &c);
    r->d[0] = c.result;
    return 1;
}

/* ReadPixel(rp a1, x d0, y d1) -> pen or -1 */
LONG h_ReadPixel(struct Regs *r)
{
    TRACE("ReadPixel");
    FOREIGN(h_ReadPixel, 1);
    struct PixCtx c;
    c.rp = (struct RastPort *)r->a[1];
    if (!rp_is_prism(c.rp))
        return 0;
    c.result = -1;
    if (!pixel_op(c.rp, RW(0), RW(1), rpix_cb, &c))
        clip_rp(c.rp, RW(0), RW(1), RW(0), RW(1), rpix_cb, &c);
    r->d[0] = c.result;
    return 1;
}

/* ---- lines ---------------------------------------------------------- */

struct LineCtx {
    struct RastPort *rp;
    WORD x0, y0, x1, y1;         /* rp coordinates                         */
    UWORD ptrn;
    UBYTE cnt;                   /* the pattern bit of the first pixel (linpatcnt) */
    BOOL oneDot;                 /* ONE_DOT: one pixel in each row         */
    BOOL skipFirst;              /* (x0,y0) was the previous line's end    */
};

/* A solid line that lies wholly inside one piece (the usual case): no
 * clipping, one loop per pixel size, a single pointer walking VRAM. Same
 * pixels as line_solid's loops (brute-forced against them, as those were
 * against Bresenham). */
static inline __attribute__((always_inline)) void line_fast_body(struct PBitMap *p, struct LineCtx *l,
                                                                 WORD ox, WORD oy, UBYTE pen, const UBYTE b)
{
    LONG x = l->x0 + ox, y = l->y0 + oy, x1 = l->x1 + ox, y1 = l->y1 + oy;
    LONG dx = x1 > x ? x1 - x : x - x1, dy = y1 > y ? y1 - y : y - y1;
    LONG rstep = y < y1 ? (LONG)p->bpr : -(LONG)p->bpr;
    BOOL right = x < x1;
    UBYTE px[4] = { 0, 0, 0, 0 };
    UBYTE *q = p->pix + y * p->bpr + x * b;
    UWORD w16 = 0;
    ULONG c4 = 0;

    if (b == 1) {
        c4 = pen * 0x01010101UL;
    } else if (b == 2) {
        w16 = pixval(p, pen);
        c4 = ((ULONG)w16 << 16) | w16;
    } else {
        pf_put(p->fmt, pen_rgb(p->rgbTab, pen), px);
    }

    if (dx >= dy) {
        /* run-slice (see line_solid): one run of pixels per row */
        LONG left = dx + 1, m, twody = 4 * dy, qq = 0, r2 = 0, rem = 0;
        if (!dy) {
            m = left;
            twody = 1;
        } else {
            /* doubled deltas, error half a unit down: see line_solid */
            LONG D = 2 * dx - twody - 2;
            qq = dx / dy;
            r2 = 4 * (dx - qq * dy);
            if (D < 0) { m = 1; rem = D + twody; }
            else       { m = D / twody + 2; rem = D - (m - 2) * twody; }
        }
        if (b == 1) {
            /* a loop for each direction: with the test inside, the compiler
             * worked the direction out again for every run, from the stack */
            if (right) {
                for (;;) {
                    if (m > left) m = left;
                    q = vrun8(q, c4, m);
                    if ((left -= m) <= 0) break;
                    q += rstep;
                    rem += r2; m = qq;
                    if (rem >= twody) { rem -= twody; m++; }
                }
            } else {
                for (;;) {
                    if (m > left) m = left;
                    q -= m;
                    vrun8(q + 1, c4, m);
                    if ((left -= m) <= 0) break;
                    q += rstep;
                    rem += r2; m = qq;
                    if (rem >= twody) { rem -= twody; m++; }
                }
            }
        } else if (b == 2) {
            for (;;) {
                if (m > left) m = left;
                if (right) { vset16((UWORD *)q, w16, c4, m); q += 2 * m; }
                else       { q -= 2 * m; vset16((UWORD *)(q + 2), w16, c4, m); }
                if ((left -= m) <= 0) break;
                q += rstep;
                rem += r2; m = qq;
                if (rem >= twody) { rem -= twody; m++; }
            }
        } else {
            /* 3/4 bytes: the longest run's worth of pixels composed once
             * in fast RAM, each run copied out */
            LONG n = dy ? qq + 2 : left, k;
            UBYTE *o = rowW;
            if (n > left) n = left;
            for (k = 0; k < n; k++, o += b) {
                o[0] = px[0]; o[1] = px[1]; o[2] = px[2];
                if (b == 4) o[3] = px[3];
            }
            for (;;) {
                if (m > left) m = left;
                if (right) { vcopy(q, rowW, m * b); q += m * b; }
                else       { q -= m * b; vcopy(q + b, rowW, m * b); }
                if ((left -= m) <= 0) break;
                q += rstep;
                rem += r2; m = qq;
                if (rem >= twody) { rem -= twody; m++; }
            }
        }
    } else {
        /* mostly vertical: one pixel per row; y always steps */
        LONG dx2 = 2 * dx, dy2 = 2 * dy, err = dx2 - dy2 + 1, n, xs = right ? b : -(LONG)b;
        if (b == 1) {
            for (n = dy + 1; n; n--) {
                *q = (UBYTE)c4;
                if (err > -dy) { err -= dy2; q += xs; }
                err += dx2; q += rstep;
            }
        } else if (b == 2) {
            for (n = dy + 1; n; n--) {
                *(UWORD *)q = w16;
                if (err > -dy) { err -= dy2; q += xs; }
                err += dx2; q += rstep;
            }
        } else if (b == 4) {
            ULONG v = ((ULONG)px[0] << 24) | ((ULONG)px[1] << 16) | ((ULONG)px[2] << 8) | px[3];
            for (n = dy + 1; n; n--) {
                *(ULONG *)q = v;
                if (err > -dy) { err -= dy2; q += xs; }
                err += dx2; q += rstep;
            }
        } else {
            /* 3 bytes in two bus cycles: byte + word or word + byte */
            UWORD w01 = ((UWORD)px[0] << 8) | px[1], w12 = ((UWORD)px[1] << 8) | px[2];
            for (n = dy + 1; n; n--) {
                if ((ULONG)q & 1) { q[0] = px[0]; *(UWORD *)(q + 1) = w12; }
                else              { *(UWORD *)q = w01; q[2] = px[2]; }
                if (err > -dy) { err -= dy2; q += xs; }
                err += dx2; q += rstep;
            }
        }
    }
}

/* line_fast_body once for each pixel size, each a function of its own.
 * As one function inlined into line_cb the loops shared its registers
 * with everything else there, and any change to line_cb moved their
 * counters and colours onto the stack or into address registers (lines
 * 5-20% slower on the 68030, a different set each time). On their own
 * they compile the same whatever happens around them. */
static __attribute__((noinline)) void line_fast8(struct PBitMap *p, struct LineCtx *l, WORD ox, WORD oy, UBYTE pen)
{
    line_fast_body(p, l, ox, oy, pen, 1);
}

static __attribute__((noinline)) void line_fast16(struct PBitMap *p, struct LineCtx *l, WORD ox, WORD oy, UBYTE pen)
{
    line_fast_body(p, l, ox, oy, pen, 2);
}

static __attribute__((noinline)) void line_fast24(struct PBitMap *p, struct LineCtx *l, WORD ox, WORD oy, UBYTE pen)
{
    line_fast_body(p, l, ox, oy, pen, p->bpp);
}

static inline __attribute__((always_inline)) void line_fast(struct PBitMap *p, struct LineCtx *l,
                                                            WORD ox, WORD oy, UBYTE pen)
{
    if (p->bpp == 1)      line_fast8(p, l, ox, oy, pen);
    else if (p->bpp == 2) line_fast16(p, l, ox, oy, pen);
    else                  line_fast24(p, l, ox, oy, pen);
}

/* Solid line (every pixel the same colour, full write mask): the same
 * Bresenham steps as line_cb, but the pixel's bytes are worked out once,
 * the row pointer moves with y, and nothing is read back from VRAM - a
 * read across Zorro II costs far more than the write. */
/* A 32-bit pen as the four VRAM bytes in a long (out of line: see line_hw) */
static __attribute__((noinline)) ULONG line_colour32(struct PBitMap *p, UBYTE pen)
{
    UBYTE px[4] = { 0, 0, 0, 0 };
    pf_put(p->fmt, pen_rgb(p->rgbTab, pen), px);
    return ((ULONG)px[0] << 24) | ((ULONG)px[1] << 16) | ((ULONG)px[2] << 8) | px[3];
}

/* The blitter attempt, out of line: with it inlined next to line_fast
 * the compiler spilled the colour and the run count to the stack inside
 * the 16-bit per-run loop (-12%). */
static __attribute__((noinline)) BOOL line_hw(struct PBitMap *p, WORD x, WORD y, WORD x1, WORD y1,
                                              UBYTE pen)
{
    UBYTE b = p->bpp, px[4] = { 0, 0, 0, 0 };
    ULONG c;
    if (!BOARD_CAN(p->bd, line) ||
        (b == 3 && !(p->bd->flags & PBF_BLIT_24)) ||
        (b == 4 && !(p->bd->flags & PBF_BLIT_32)))
        return FALSE;
    if (b == 1)      c = pen;
    else if (b == 2) c = pixval(p, pen);
    else if (b == 3) {
        pf_put(p->fmt, pen_rgb(p->rgbTab, pen), px);
        c = ((ULONG)px[0] << 16) | ((ULONG)px[1] << 8) | px[2];
    } else {
        pf_put(p->fmt, pen_rgb(p->rgbTab, pen), px);
        c = ((ULONG)px[0] << 24) | ((ULONG)px[1] << 16) | ((ULONG)px[2] << 8) | px[3];
    }
    return pbm_line(p, x, y, x1 - x, y1 - y, c) == PR_DONE;
}

/* The solid line a clip edge cuts: every pixel tested. Out of line, so the
 * lines that need no clipping (nearly all) do not pay for its registers. */
static __attribute__((noinline)) void line_clipped(struct PBitMap *p, struct LineCtx *l, WORD bx0, WORD by0,
                       WORD bx1, WORD by1, WORD ox, WORD oy, UBYTE pen)
{
    WORD x = l->x0 + ox, y = l->y0 + oy, x1 = l->x1 + ox, y1 = l->y1 + oy;
    WORD dx = x1 > x ? x1 - x : x - x1, dy = y1 > y ? y1 - y : y - y1;
    WORD sx = x < x1 ? 1 : -1, sy = y < y1 ? 1 : -1;
    /* The native rule (graphics.library, checked on the A4000 with lines
     * whose long delta is exactly twice the short one): after i steps along
     * the longer axis the line has moved round(i * S / L) along the shorter,
     * halves rounded UP, from the starting end, in every direction. Plain
     * Bresenham rounds a half down; working in doubled deltas with the
     * error moved half a unit gives the native pixels (brute-forced
     * against the formula for every delta up to 90). */
    LONG dx2 = 2 * (LONG)dx, dy2 = 2 * (LONG)dy;
    LONG err = dx2 - dy2 + (dx > dy ? -1 : dx < dy ? 1 : 0), e2;
    LONG rstep = sy > 0 ? (LONG)p->bpr : -(LONG)p->bpr;
    UBYTE b = p->bpp, px[4] = { 0, 0, 0, 0 };
    UWORD w16 = 0;
    UBYTE *row = p->pix + (LONG)y * p->bpr;

    if (b == 1)      px[0] = pen;
    else if (b == 2) w16 = pixval(p, pen);
    else             pf_put(p->fmt, pen_rgb(p->rgbTab, pen), px);

    if (dx >= dy && dy > 0) {
        /* Mostly horizontal, run-slice: the same pixels as the Bresenham
         * steps below (checked by brute force over every slope up to 200),
         * but a row at a time. With error e at a run's first pixel and
         * D = 2e - dx, the run is 1 pixel if D < 0, else D / 2dy + 2; after
         * that every run is dx / dy pixels, plus one whenever the running
         * remainder passes 2dy - so the divisions happen once per line. */
        LONG ldx = dx2, ldy = dy2, left = dx + 1, cx = x, cy = y, m;
        LONG twody = 2 * ldy, q = ldx / ldy, r2 = 2 * (ldx - q * ldy), rem;
        LONG D = ldx - twody - 2;
        if (D < 0) { m = 1; rem = D + twody; }
        else       { m = D / twody + 2; rem = D - (m - 2) * twody; }
        for (;;) {
            if (m > left)
                m = left;
            {
                LONG lo = sx > 0 ? cx : cx - m + 1, hi = lo + m - 1, k;
                if (lo < bx0) lo = bx0;
                if (hi > bx1) hi = bx1;
                if (cy >= by0 && cy <= by1 && lo <= hi) {
                    switch (b) {
                    case 1: {
                        /* Zorro II is 16 bits wide: a byte write costs a
                         * whole bus cycle, so write words and longs */
                        UBYTE *q = row + lo, c = px[0];
                        LONG cnt = hi - lo + 1;
                        if (((ULONG)q & 1) && cnt) { *q++ = c; cnt--; }
                        if (cnt >= 4) {
                            ULONG c4 = c * 0x01010101UL;
                            if (((ULONG)q & 2) && cnt >= 2) { *(UWORD *)q = c4; q += 2; cnt -= 2; }
                            for (; cnt >= 4; cnt -= 4, q += 4) *(ULONG *)q = c4;
                        }
                        if (cnt >= 2) { *(UWORD *)q = c * 0x0101; q += 2; cnt -= 2; }
                        if (cnt) *q = c;
                        break;
                    }
                    case 2:  { UWORD *q = (UWORD *)row + lo;
                               for (k = lo; k <= hi; k++) *q++ = w16; } break;
                    default:
                        if (hi - lo < 24) {
                            for (k = lo; k <= hi; k++) {
                                UBYTE *q = row + k * b;
                                q[0] = px[0]; q[1] = px[1]; q[2] = px[2];
                                if (b == 4) q[3] = px[3];
                            }
                        } else {
                            /* compose in fast RAM, out with long writes */
                            UBYTE *q = rowW;
                            for (k = lo; k <= hi; k++, q += b) {
                                q[0] = px[0]; q[1] = px[1]; q[2] = px[2];
                                if (b == 4) q[3] = px[3];
                            }
                            CopyMem(rowW, row + lo * b, (hi - lo + 1) * b);
                        }
                    }
                }
            }
            left -= m;
            if (left <= 0)
                break;
            cx += m * sx;
            cy += sy;
            row += rstep;
            rem += r2;
            m = q;
            if (rem >= twody) { rem -= twody; m++; }
        }
        return;
    }
    for (;;) {
        if (x >= bx0 && x <= bx1 && y >= by0 && y <= by1) {
            switch (b) {
            case 1:  row[x] = px[0]; break;
            case 2:  ((UWORD *)row)[x] = w16; break;
            default: {
                UBYTE *q = row + (LONG)x * b;
                q[0] = px[0]; q[1] = px[1]; q[2] = px[2];
                if (b == 4) q[3] = px[3];
            }
            }
        }
        if (x == x1 && y == y1)
            break;
        e2 = 2 * err;
        if (e2 > -dy2) { err -= dy2; x += sx; }
        if (e2 < dx2)  { err += dx2; y += sy; row += rstep; }
    }
}

/* Plot the part of the line that falls in this piece. */
/* On a PBF_LINE_SHORT board a line whose deltas are both at most this
 * stays on the CPU: a Zorro2RTG LINE job (about 9 register writes) costs
 * what 5-6 CPU pixels do on a Zorro II bus. */
#define LINE_SHORT_MIN 6

static inline __attribute__((always_inline)) void line_solid(struct PBitMap *p, struct LineCtx *l,
                                                             WORD bx0, WORD by0, WORD bx1, WORD by1,
                                                             WORD ox, WORD oy, UBYTE pen)
{
    WORD x = l->x0 + ox, y = l->y0 + oy, x1 = l->x1 + ox, y1 = l->y1 + oy;
    WORD dx = x1 > x ? x1 - x : x - x1, dy = y1 > y ? y1 - y : y - y1;

    /* nothing to clip? */
    if ((x < x1 ? x : x1) >= bx0 && (x < x1 ? x1 : x) <= bx1 &&
        (y < y1 ? y : y1) >= by0 && (y < y1 ? y1 : y) <= by1) {
        /* long enough to be worth a blitter command (a board with a direct
         * drawLine hook was offered the line already: line_direct) */
        /* (only a board with a line op pays for the call; the rest of the
         * board tests are line_hw's. The line loss once put down to register
         * pressure here was libnix's memset - see the Makefile) */
        if (p->inVram && (dx > 40 || dy > 40) && BOARD_CAN(p->bd, line) && line_hw(p, x, y, x1, y1, pen))
            return;
        line_fast(p, l, ox, oy, pen);
        return;
    }

    line_clipped(p, l, bx0, by0, bx1, by1, ox, oy, pen);
}

/* A board with a direct drawLine hook (the ZZ9000): a solid line that
 * needs no clipping goes straight to it, as 1.0 did - through the surface
 * layer the A4000 drew a fifth fewer lines. Out of line_solid on purpose:
 * there it cost the 68030's software line loop its registers (-8%).
 * FALSE: not done, draw it the usual way. */
static __attribute__((noinline)) BOOL line_direct(struct PBitMap *p, struct LineCtx *l,
                                                  WORD bx0, WORD by0, WORD bx1, WORD by1,
                                                  WORD ox, WORD oy, UBYTE pen)
{
    WORD x = l->x0 + ox, y = l->y0 + oy, x1 = l->x1 + ox, y1 = l->y1 + oy;
    WORD dx = x1 > x ? x1 - x : x - x1, dy = y1 > y ? y1 - y : y - y1;
    UBYTE b = p->bpp;
    /* 40 is the limit chosen for the ZZ9000; a board that sets
     * PBF_LINE_SHORT (a line engine behind a few register writes) gets
     * every line longer than LINE_SHORT_MIN */
    WORD min = (p->bd->flags & PBF_LINE_SHORT) ? LINE_SHORT_MIN : 40;
    if (b == 3 || (dx <= min && dy <= min) || (b == 4 && !(p->bd->flags & PBF_BLIT_32)) || !HW_OK(p))
        return FALSE;
    if ((x < x1 ? x : x1) < bx0 || (x < x1 ? x1 : x) > bx1 ||
        (y < y1 ? y : y1) < by0 || (y < y1 ? y1 : y) > by1)
        return FALSE;                    /* clipped: the usual way */
    p->bd->drawLine(p->bd, p->vramOff, p->bpr, b, x, y, x1 - x, y1 - y,
                   b == 1 ? pen : b == 2 ? pixval(p, pen) : line_colour32(p, pen));
    return !(p->bd->flags & PBF_ACCEL_BROKEN);
}

/* Every line that is not a plain solid one: a pattern, COMPLEMENT or
 * INVERSVID, a write mask, ONE_DOT. */
static __attribute__((noinline)) void line_pattern(struct PBitMap *p, struct LineCtx *l,
                                                   WORD bx0, WORD by0, WORD bx1, WORD by1,
                                                   WORD ox, WORD oy)
{
    struct RastPort *rp = l->rp;
    WORD x = l->x0, y = l->y0, dx, dy, sx, sy, n = 0, rowy;
    LONG dx2, dy2, err, e2;
    UBYTE fg = rp->FgPen, bg = rp->BgPen;

    dx = l->x1 > x ? l->x1 - x : x - l->x1;
    dy = l->y1 > y ? l->y1 - y : y - l->y1;
    sx = x < l->x1 ? 1 : -1;
    sy = y < l->y1 ? 1 : -1;
    dx2 = 2 * (LONG)dx;
    dy2 = 2 * (LONG)dy;
    err = dx2 - dy2 + (dx > dy ? -1 : dx < dy ? 1 : 0);   /* see line_solid */
    rowy = y - 1;                            /* not the first row's */
    for (;;) {
        WORD px = x + ox, py = y + oy;
        /* ONE_DOT (the blitter's single-dot mode, made for the outlines of
         * shapes it fills): of a flat line's pixels in one row only the
         * first one drawn. The pattern goes on over those left out. */
        BOOL dot = !l->oneDot || y != rowy;
        rowy = y;
        if (dot && px >= bx0 && px <= bx1 && py >= by0 && py <= by1) {
            UBYTE pen = 0;
            /* the ROM's pattern bit: linpatcnt for the first pixel, one
             * lower for each one after it */
            BOOL bit = (l->ptrn >> ((l->cnt - n) & 15)) & 1;
            UBYTE op = rule(rp->DrawMode, bit, fg, bg, &pen);
            /* the corner a COMPLEMENT polyline has drawn already: the ROM
             * inverts it once more before the line, so it stays where the
             * line draws it and changes where the pattern has a gap */
            if (n == 0 && l->skipFirst)
                op = op ? 0 : 2;
            put_px(p, p->pix + (ULONG)py * p->bpr, px, op, pen, rp->Mask);
        }
        if (x == l->x1 && y == l->y1)
            break;
        e2 = 2 * err;
        if (e2 > -dy2) { err -= dy2; x += sx; }
        if (e2 < dx2)  { err += dx2; y += sy; }
        n++;
    }
}

/* Only the choice of the loop: see line_fast8 for why each is a function
 * of its own */
static void line_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                    WORD ox, WORD oy, void *ctx)
{
    struct LineCtx *l = ctx;
    struct RastPort *rp = l->rp;

    /* solid pattern, plain JAM1/JAM2 drawing in the foreground pen */
    if (l->ptrn == 0xffff && !l->oneDot && rp->Mask == 0xff && !(rp->DrawMode & (COMPLEMENT | INVERSVID))) {
        UBYTE fg = rp->FgPen;
        if (p->bd->drawLine && line_direct(p, l, bx0, by0, bx1, by1, ox, oy, fg))
            return;
        line_solid(p, l, bx0, by0, bx1, by1, ox, oy, fg);
        return;
    }
    line_pattern(p, l, bx0, by0, bx1, by1, ox, oy);
}

/* What only a patterned or ONE_DOT line needs, out of do_draw: there it
 * was paid by every solid line (with the rest of 1.5 beta 13's line work
 * some 25 instructions a line, 3-6% of the 68030's lines). */
static __attribute__((noinline)) void line_setup(struct RastPort *rp, struct LineCtx *l)
{
    l->cnt = rp->linpatcnt;
    l->oneDot = (rp->Flags & ONE_DOT) != 0;
}

static void do_draw(struct RastPort *rp, WORD x1, WORD y1)
{
    struct LineCtx l;
    WORD x0 = rp->cp_x, y0 = rp->cp_y;

    l.rp = rp;
    l.x0 = x0; l.y0 = y0; l.x1 = x1; l.y1 = y1;
    l.ptrn = rp->LinePtrn;
    /* Move() sets FRST_DOT and every Draw() clears it, so a polyline draws
     * each vertex once, with the segment that ends there. Only COMPLEMENT
     * can tell: drawn twice, a vertex flips back to the background. With
     * JAM2 as well the ROM draws it twice all the same. */
    l.skipFirst = !(rp->Flags & FRST_DOT) && (rp->DrawMode & (COMPLEMENT | JAM2)) == COMPLEMENT;
    rp->Flags &= ~FRST_DOT;
    if (l.ptrn == 0xffff && !(rp->Flags & ONE_DOT)) {
        l.cnt = 15;
        l.oneDot = FALSE;
    } else {
        line_setup(rp, &l);
    }
    /* The pattern runs on through a polyline: Move() starts it at bit 15,
     * each line takes it back by its longer side, so its last pixel and
     * the next line's first share a bit (as in the ROM, which counts on
     * for a solid line too). */
    {
        WORD dx = x1 > x0 ? x1 - x0 : x0 - x1, dy = y1 > y0 ? y1 - y0 : y0 - y1;
        rp->linpatcnt -= dx > dy ? dx : dy;
    }
    if (l.ptrn == 0xffff && !l.oneDot && (x0 == x1 || y0 == y1) && !(rp->DrawMode & (COMPLEMENT | INVERSVID))) {
        /* solid horizontal/vertical: a 1-pixel fill */
        struct PenCtx c;
        c.pen = rp->FgPen;
        c.mask = rp->Mask;
        clip_rp_q(rp, x0 < x1 ? x0 : x1, y0 < y1 ? y0 : y1,
                      x0 < x1 ? x1 : x0, y0 < y1 ? y1 : y0, pen_cb, &c, TRUE);
    } else {
        clip_rp_q(rp, x0 < x1 ? x0 : x1, y0 < y1 ? y0 : y1,
                      x0 < x1 ? x1 : x0, y0 < y1 ? y1 : y0, line_cb, &l, TRUE);
    }
    rp->cp_x = x1;
    rp->cp_y = y1;
}

/* Draw(rp a1, x d0, y d1) */
LONG h_Draw(struct Regs *r)
{
    TRACE("Draw");
    FOREIGN(h_Draw, 1);
    struct RastPort *rp = (struct RastPort *)r->a[1];
    if (!rp_is_prism(rp))
        return 0;
    do_draw(rp, RW(0), RW(1));
    return 1;
}

/* PolyDraw(rp a1, count d0, array a0) */
LONG h_PolyDraw(struct Regs *r)
{
    TRACE("PolyDraw");
    FOREIGN(h_PolyDraw, 1);
    struct RastPort *rp = (struct RastPort *)r->a[1];
    const WORD *a = (const WORD *)r->a[0];
    WORD n = RW(0), i;
    if (!rp_is_prism(rp))
        return 0;
    for (i = 0; i < n; i++)
        do_draw(rp, a[i * 2], a[i * 2 + 1]);
    return 1;
}

/* ---- ellipses -------------------------------------------------------
 *
 * DrawEllipse (and DrawCircle, a macro for it): left to the ROM, an
 * ellipse on one of our bitmaps cost about 16 us a dot on a 68030 A2000
 * (P96Speed), none of it through a function PrismD patched. Here the
 * dots are the ROM's own (ellipse.h), drawn like the dots of a solid
 * line in the RastPort's draw mode and write mask, clipped per dot to
 * each piece. A board with an ellipse operation gets the solid ones; the
 * rest are written straight into the bitmap. The pen position stays. */
#include "ellipse.h"

struct EllCtx {
    struct RastPort *rp;
    WORD cx, cy, a, b;
};

/* one piece's dot writer: bitmap coordinates, the piece's bounds */
struct EllDots {
    struct PBitMap *p;
    LONG cx, cy;                 /* the centre in the bitmap */
    WORD bx0, by0, bx1, by1;
    UBYTE op, pen, mask;
    ULONG c;                     /* the solid pixel, 8/16/32-bit */
    UBYTE px[4];                 /* ...and as bytes, 24-bit */
};

#define ELL_AT(d, dx, dy, X, Y) \
    LONG X = (d)->cx + (dx), Y = (d)->cy + (dy); \
    if (X < (d)->bx0 || X > (d)->bx1 || Y < (d)->by0 || Y > (d)->by1) return

static inline __attribute__((always_inline)) void ell_dot8(void *ctx, WORD dx, WORD dy)
{
    struct EllDots *d = ctx;
    ELL_AT(d, dx, dy, X, Y);
    d->p->pix[Y * d->p->bpr + X] = (UBYTE)d->c;
}

static inline __attribute__((always_inline)) void ell_dot16(void *ctx, WORD dx, WORD dy)
{
    struct EllDots *d = ctx;
    ELL_AT(d, dx, dy, X, Y);
    *(UWORD *)(d->p->pix + Y * d->p->bpr + X * 2) = (UWORD)d->c;
}

static inline __attribute__((always_inline)) void ell_dot32(void *ctx, WORD dx, WORD dy)
{
    struct EllDots *d = ctx;
    ELL_AT(d, dx, dy, X, Y);
    *(ULONG *)(d->p->pix + Y * d->p->bpr + X * 4) = d->c;
}

static inline __attribute__((always_inline)) void ell_dot24(void *ctx, WORD dx, WORD dy)
{
    struct EllDots *d = ctx;
    UBYTE *q;
    ELL_AT(d, dx, dy, X, Y);
    q = d->p->pix + Y * d->p->bpr + X * 3;
    q[0] = d->px[0]; q[1] = d->px[1]; q[2] = d->px[2];
}

/* complement, or a pen through a partial write mask */
static void ell_dot_rule(void *ctx, WORD dx, WORD dy)
{
    struct EllDots *d = ctx;
    ELL_AT(d, dx, dy, X, Y);
    put_px(d->p, d->p->pix + Y * d->p->bpr, (WORD)X, d->op, d->pen, d->mask);
}
#undef ELL_AT

/* The board's ellipse operation, out of line (see line_hw). FALSE: not
 * done, draw it on the CPU. */
static __attribute__((noinline)) BOOL ell_hw(struct EllDots *d, WORD a, WORD b)
{
    struct PBitMap *p = d->p;
    if (p->bpp == 3 || (p->bpp == 4 && !(p->bd->flags & PBF_BLIT_32)))
        return FALSE;
    return pbm_hw_ellipse(p, (WORD)d->cx, (WORD)d->cy, a, b, d->bx0, d->by0, d->bx1, d->by1,
                          d->c) == PR_DONE;
}

static void ell_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                   WORD ox, WORD oy, void *ctx)
{
    struct EllCtx *e = ctx;
    struct RastPort *rp = e->rp;
    struct EllDots d;

    d.p = p;
    d.cx = (LONG)e->cx + ox;
    d.cy = (LONG)e->cy + oy;
    d.bx0 = bx0; d.by0 = by0; d.bx1 = bx1; d.by1 = by1;
    d.mask = rp->Mask;
    d.pen = 0;
    /* every dot is a set bit of a solid line */
    d.op = rule(rp->DrawMode, TRUE, rp->FgPen, rp->BgPen, &d.pen);
    if (!d.op || !d.mask)
        return;
    if (d.op == 2 || (p->bpp == 1 && d.mask != 0xff)) {
        ellipse_walk(e->a, e->b, ell_dot_rule, &d);
        return;
    }
    if (p->bpp == 1) {
        d.c = d.pen;
    } else if (p->bpp == 2) {
        d.c = pixval(p, d.pen);
    } else {
        pf_put(p->fmt, pen_rgb(p->rgbTab, d.pen), d.px);
        d.c = ((ULONG)d.px[0] << 24) | ((ULONG)d.px[1] << 16) | ((ULONG)d.px[2] << 8) | d.px[3];
        if (p->bpp == 3)
            d.c >>= 8;
    }
    if (p->inVram && BOARD_CAN(p->bd, ellipse) && ell_hw(&d, e->a, e->b))
        return;
    switch (p->bpp) {
    case 1:  ellipse_walk(e->a, e->b, ell_dot8, &d); break;
    case 2:  ellipse_walk(e->a, e->b, ell_dot16, &d); break;
    case 3:  ellipse_walk(e->a, e->b, ell_dot24, &d); break;
    default: ellipse_walk(e->a, e->b, ell_dot32, &d); break;
    }
}

/* DrawEllipse(rp a1, xCenter d0, yCenter d1, a d2, b d3) */
LONG h_DrawEllipse(struct Regs *r)
{
    TRACE("DrawEllipse");
    FOREIGN(h_DrawEllipse, 1);
    struct EllCtx e;
    LONG x0, y0, x1, y1;

    e.rp = (struct RastPort *)r->a[1];
    e.cx = RW(0); e.cy = RW(1); e.a = RW(2); e.b = RW(3);
    if (!rp_is_prism(e.rp) || e.a < 0 || e.b < 0)
        return 0;                        /* negative radii: whatever the ROM does */
    x0 = (LONG)e.cx - e.a; x1 = (LONG)e.cx + e.a;
    y0 = (LONG)e.cy - e.b; y1 = (LONG)e.cy + e.b;
    if (x1 < -32768 || y1 < -32768 || x0 > 32767 || y0 > 32767)
        return 1;
    if (x0 < -32768) x0 = -32768;
    if (y0 < -32768) y0 = -32768;
    if (x1 > 32767) x1 = 32767;
    if (y1 > 32767) y1 = 32767;
    /* a small one in Forbid() like a line; a big one, up to a few thousand
     * dots over Zorro, under the locks */
    clip_rp_q(e.rp, (WORD)x0, (WORD)y0, (WORD)x1, (WORD)y1, ell_cb, &e,
              (LONG)e.a + e.b <= 128);
    return 1;
}

/* ---- templates and text ---------------------------------------------
 *
 * Text and BltTemplate both end up as a 1-bit template expanded through
 * the draw mode. Text first builds the whole string's template in fast
 * RAM (glyphs, bold smear, underline), so the bitmap is written once per
 * pixel - and for JAM2 a row at a time, composed in fast RAM and copied
 * with long writes, which is what the Zorro bus likes.
 */

/* 8 template bits starting at bit position pos (MSB first). Reads one
 * byte past the bits it needs; callers' templates allow for that. */
static inline UBYTE get8(const UBYTE *src, LONG pos)
{
    const UBYTE *s = src + (pos >> 3);
    UBYTE sh = pos & 7;
    return sh ? (UBYTE)((s[0] << sh) | (s[1] >> (8 - sh))) : s[0];
}

/* OR n bits from src (starting at bit sbit) into dst at bit dbit. */
static void or_bits(UBYTE *dst, LONG dbit, const UBYTE *src, LONG sbit, WORD n)
{
    WORD k;
    for (k = 0; k < n; k += 8) {
        UBYTE v = get8(src, sbit + k);
        LONG d = dbit + k;
        UBYTE sh = d & 7;
        if (n - k < 8)
            v &= (UBYTE)(0xff << (8 - (n - k)));
        if (!v)
            continue;
        dst[d >> 3] |= v >> sh;
        if (sh)
            dst[(d >> 3) + 1] |= (UBYTE)(v << (8 - sh));
    }
}

/* JAM2 for 2/3/4-byte pixels: a template nibble picks 4 pixels' worth of
 * bytes (b longs) from a table built for the fg/bg pair, cached across
 * rows and calls; the row goes out with one CopyMem. */
static ULONG jamTab[16][4];
static UBYTE jamKey[9];

static void jam2_row(UBYTE b, const UBYTE *f, const UBYTE *g, const UBYTE *src, LONG bp,
                     UBYTE invb, WORD n, UBYTE *dst)
{
    ULONG *o = rowWbuf;
    WORD i;
    UBYTE j, k, q;

    if (jamKey[0] != b || memcmp(jamKey + 1, f, b) || memcmp(jamKey + 5, g, b)) {
        for (j = 0; j < 16; j++) {
            UBYTE *e = (UBYTE *)jamTab[j];
            for (k = 0; k < 4; k++) {
                const UBYTE *c = (j & (8 >> k)) ? f : g;
                for (q = 0; q < b; q++)
                    *e++ = c[q];
            }
        }
        jamKey[0] = b;
        memcpy(jamKey + 1, f, b);
        memcpy(jamKey + 5, g, b);
    }
    for (i = 0; i < n; i += 8, bp += 8) {
        UBYTE v = get8(src, bp) ^ invb;
        const ULONG *h = jamTab[v >> 4], *l = jamTab[v & 15];
        switch (b) {
        case 2: o[0] = h[0]; o[1] = h[1]; o[2] = l[0]; o[3] = l[1]; o += 4; break;
        case 3: o[0] = h[0]; o[1] = h[1]; o[2] = h[2];
                o[3] = l[0]; o[4] = l[1]; o[5] = l[2]; o += 6; break;
        default: o[0] = h[0]; o[1] = h[1]; o[2] = h[2]; o[3] = h[3];
                 o[4] = l[0]; o[5] = l[1]; o[6] = l[2]; o[7] = l[3]; o += 8; break;
        }
    }
    vcopy(dst, rowW, (LONG)n * b);
}

/* expand_row for 24/32-bit: JAM2 rows composed in fast RAM, JAM1 and
 * complement per set bit. */
static void expand_deep(struct PBitMap *p, UBYTE *d, WORD n, const UBYTE *src, LONG bp,
                        UBYTE dm, UBYTE invb, UBYTE fg, UBYTE bg)
{
    UBYTE f[4], g[4], b = p->bpp, v, k, cnt;
    WORD i;

    pf_put(p->fmt, pen_rgb(p->rgbTab, fg), f);
    pf_put(p->fmt, pen_rgb(p->rgbTab, bg), g);
    if ((dm & JAM2) && !(dm & COMPLEMENT)) {
        jam2_row(b, f, g, src, bp, invb, n, d);
        return;
    }
    if (!(dm & COMPLEMENT)) {
        /* JAM1: a pixel is one long (32-bit) or a word and a byte
         * (24-bit) on the bus, not three or four byte writes. (Copying
         * whole runs of set bits was tried: slower, even on the A2000.) */
        ULONG f32 = ((ULONG)f[0] << 24) | ((ULONG)f[1] << 16) | ((ULONG)f[2] << 8) | f[3];
        UWORD w01 = ((UWORD)f[0] << 8) | f[1], w12 = ((UWORD)f[1] << 8) | f[2];
        for (i = 0; i < n; i += 8, bp += 8) {
            if (!(v = get8(src, bp) ^ invb))
                continue;
            cnt = (n - i < 8) ? n - i : 8;
            for (k = 0; k < cnt; k++)
                if (v & (0x80 >> k)) {
                    UBYTE *q = d + (ULONG)(i + k) * b;
                    if (b == 4)              *(ULONG *)q = f32;
                    else if ((ULONG)q & 1) { q[0] = f[0]; *(UWORD *)(q + 1) = w12; }
                    else                   { *(UWORD *)q = w01; q[2] = f[2]; }
                }
        }
        return;
    }
    for (i = 0; i < n; i += 8, bp += 8) {
        /* COMPLEMENT with JAM2: the whole rectangle (see expand_row) */
        if (!(v = (dm & JAM2) ? 0xff : get8(src, bp) ^ invb))
            continue;
        cnt = (n - i < 8) ? n - i : 8;
        for (k = 0; k < cnt; k++)
            if (v & (0x80 >> k)) {
                UBYTE *q = d + (ULONG)(i + k) * b;
                pf_put(p->fmt, pf_get(p->fmt, q) ^ 0xffffff, q);
            }
    }
}

/* Expand one template row into bitmap row y, pixels bx0..bx1; template
 * bit `bit0` (MSB-first) lands on bx0. Works 8 template bits at a time. */
static void expand_row(struct PBitMap *p, WORD y, WORD bx0, WORD bx1,
                       const UBYTE *src, LONG bit0, struct RastPort *rp)
{
    UBYTE dm = rp->DrawMode, mask = rp->Mask, fg = rp->FgPen, bg = rp->BgPen;
    UBYTE invb = (dm & INVERSVID) ? 0xff : 0, v, k, cnt;
    WORD n = bx1 - bx0 + 1, i;
    UBYTE *row = p->pix + (ULONG)y * p->bpr;
    LONG bp = bit0;

    if (!mask || n <= 0)
        return;
    if (n > MAXW) n = MAXW;

    if (p->bpp >= 3) {
        expand_deep(p, row + (ULONG)bx0 * p->bpp, n, src, bp, dm, invb, fg, bg);
        return;
    }
    if (dm & COMPLEMENT) {
        /* with JAM2 as well the ROM inverts the whole rectangle, under the
         * clear bits too: its minterm is "picture inverted", whatever the
         * template says (as a fill does, fill_rect) */
        for (i = 0; i < n; i += 8, bp += 8) {
            if (!(v = (dm & JAM2) ? 0xff : get8(src, bp) ^ invb))
                continue;
            cnt = (n - i < 8) ? n - i : 8;
            for (k = 0; k < cnt; k++)
                if (v & (0x80 >> k)) {
                    if (p->bpp == 2) ((UWORD *)row)[bx0 + i + k] ^= 0xffff;
                    else             row[bx0 + i + k] ^= mask;
                }
        }
        return;
    }
    if (dm & JAM2) {
        if (p->bpp == 2) {
            UWORD f = pixval(p, fg), g = pixval(p, bg);
            jam2_row(2, (const UBYTE *)&f, (const UBYTE *)&g, src, bp, invb, n,
                     (UBYTE *)((UWORD *)row + bx0));
        } else if (mask == 0xff) {
            /* nibble -> four pixels, one long write each */
            ULONG tab[16];
            UBYTE j;
            for (j = 0; j < 16; j++)
                tab[j] = ((ULONG)((j & 8) ? fg : bg) << 24) | ((ULONG)((j & 4) ? fg : bg) << 16) |
                         ((ULONG)((j & 2) ? fg : bg) << 8) | ((j & 1) ? fg : bg);
            for (i = 0; i < n; i += 8, bp += 8) {
                v = get8(src, bp) ^ invb;
                ((ULONG *)(rowA + i))[0] = tab[v >> 4];
                ((ULONG *)(rowA + i))[1] = tab[v & 15];
            }
            CopyMem(rowA, row + bx0, n);
        } else {
            for (i = 0; i < n; i += 8, bp += 8) {
                v = get8(src, bp) ^ invb;
                cnt = (n - i < 8) ? n - i : 8;
                for (k = 0; k < cnt; k++)
                    row[bx0 + i + k] = (row[bx0 + i + k] & ~mask) |
                                       (((v & (0x80 >> k)) ? fg : bg) & mask);
            }
        }
        return;
    }
    /* JAM1: only the set bits */
    for (i = 0; i < n; i += 8, bp += 8) {
        if (!(v = get8(src, bp) ^ invb))
            continue;
        cnt = (n - i < 8) ? n - i : 8;
        if (p->bpp == 2) {
            UWORD f = pixval(p, fg), *w = (UWORD *)row + bx0 + i;
            for (k = 0; k < cnt; k++)
                if (v & (0x80 >> k)) w[k] = f;
        } else if (mask == 0xff) {
            UBYTE *b = row + bx0 + i;
            for (k = 0; k < cnt; k++)
                if (v & (0x80 >> k)) b[k] = fg;
        } else {
            UBYTE *b = row + bx0 + i;
            for (k = 0; k < cnt; k++)
                if (v & (0x80 >> k)) b[k] = (b[k] & ~mask) | (fg & mask);
        }
    }
}

struct TmplCtx {
    struct RastPort *rp;
    const UBYTE *src;            /* 1-bit template                         */
    LONG  srcBit;                /* bit offset of rp x = tx in each row    */
    WORD  srcMod;                /* bytes per template row                 */
    WORD  tx, ty;                /* rp coords of the template's (0,0)      */
};

/* the piece's template, byte aligned, for the board's colour expansion */
static UBYTE xtmpl[8192];

/* The RastPort's pens as the board's expand and pattern operations take
 * them: the pixel as the 68k stores it. Noinline: bebbo gcc 6.5.0b
 * forced it into tmpl_cb and then never loaded the board pointer before the
 * byte-aligned branch's expandRect call. */
static __attribute__((noinline)) void tmpl_pens(struct PBitMap *p, const struct RastPort *rp, ULONG *fgv, ULONG *bgv)
{
    if (p->bpp == 4) {
        /* 32-bit: the four VRAM bytes, as the 68k stores the pixel */
        UBYTE e[4] = { 0, 0, 0, 0 };
        pf_put(p->fmt, pen_rgb(p->rgbTab, rp->FgPen), e);
        *fgv = ((ULONG)e[0] << 24) | ((ULONG)e[1] << 16) | ((ULONG)e[2] << 8) | e[3];
        pf_put(p->fmt, pen_rgb(p->rgbTab, rp->BgPen), e);
        *bgv = ((ULONG)e[0] << 24) | ((ULONG)e[1] << 16) | ((ULONG)e[2] << 8) | e[3];
    } else if (p->bpp == 3) {
        /* 24-bit: the three VRAM bytes as $00b0b1b2 */
        UBYTE e[4] = { 0, 0, 0, 0 };
        pf_put(p->fmt, pen_rgb(p->rgbTab, rp->FgPen), e);
        *fgv = ((ULONG)e[0] << 16) | ((ULONG)e[1] << 8) | e[2];
        pf_put(p->fmt, pen_rgb(p->rgbTab, rp->BgPen), e);
        *bgv = ((ULONG)e[0] << 16) | ((ULONG)e[1] << 8) | e[2];
    } else {
        *fgv = pixval(p, rp->FgPen);
        *bgv = pixval(p, rp->BgPen);
    }
}

/* the board can expand or pattern-fill on this bitmap in this draw mode */
static inline __attribute__((always_inline)) BOOL tmpl_board(struct PBitMap *p, const struct RastPort *rp,
                                                             LONG area)
{
    return p->inVram && rp->Mask == 0xff && !(rp->DrawMode & COMPLEMENT) && area >= 64 &&
        (p->bpp <= 2 ||
         (p->bpp == 3 && (p->bd->flags & PBF_BLIT_24)) ||
         (p->bpp == 4 && (p->bd->flags & PBF_BLIT_32)));
}

static void tmpl_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                    WORD ox, WORD oy, void *ctx)
{
    struct TmplCtx *t = ctx;
    struct RastPort *rp = t->rp;
    WORD y, w = bx1 - bx0 + 1, h = by1 - by0 + 1;
    UBYTE dm = rp->DrawMode;

    /* On the card's blitter (Cirrus colour expansion): JAM1 = transparent,
     * JAM2 = opaque, INVERSVID = the template inverted. */
    if (BOARD_CAN(p->bd, expand) && tmpl_board(p, rp, (LONG)w * h)) {
        ULONG rb = ((ULONG)w + 7) >> 3, k, fgv, bgv;
        UBYTE invb = (dm & INVERSVID) ? 0xff : 0;
        LONG sbit0 = t->srcBit + (bx0 - ox - t->tx);
        /* 8 and 16-bit, where nearly all text is drawn: the pens here, no
         * call (tmpl_pens as a call cost Text 2-3% on the 68030) */
        if (p->bpp <= 2) {
            fgv = pixval(p, rp->FgPen);
            bgv = pixval(p, rp->BgPen);
        } else
            tmpl_pens(p, rp, &fgv, &bgv);
        if (!invb && !(sbit0 & 7) && sbit0 >= 0) {
            /* byte-aligned (unclipped text always is): the template rows
             * go to the chip as they are */
            const UBYTE *src = t->src + (LONG)(by0 - oy - t->ty) * t->srcMod + (sbit0 >> 3);
            if (pbm_expand(p, bx0, by0, w, h, src,
                                 t->srcMod, fgv, bgv,
                                 !(dm & JAM2)) == PR_DONE)
                return;
        } else if (rb * h <= sizeof(xtmpl)) {
            UBYTE *o = xtmpl;
            LONG sbit = t->srcBit + (bx0 - ox - t->tx);
            for (y = by0; y <= by1; y++) {
                const UBYTE *src = t->src + (LONG)(y - oy - t->ty) * t->srcMod;
                for (k = 0; k < rb; k++)
                    *o++ = get8(src, sbit + (LONG)k * 8) ^ invb;
            }
            if (pbm_expand(p, bx0, by0, w, h, xtmpl, rb,
                                 fgv, bgv, !(dm & JAM2)) == PR_DONE)
                return;
        }
    }
    for (y = by0; y <= by1; y++)
        expand_row(p, y, bx0, bx1, t->src + (LONG)(y - oy - t->ty) * t->srcMod,
                   t->srcBit + (bx0 - ox - t->tx), t->rp);
}

void blt_template(struct RastPort *rp, const UBYTE *src, WORD srcBit, WORD srcMod,
                  WORD x, WORD y, WORD w, WORD h)
{
    struct TmplCtx t;

    t.rp = rp;
    t.src = src;
    t.srcBit = srcBit;
    t.srcMod = srcMod;
    t.tx = x;
    t.ty = y;
    clip_rp_q(rp, x, y, x + w - 1, y + h - 1, tmpl_cb, &t, (LONG)w * h <= QUICK_AREA);
}

/* ---- RectFill with an area pattern on a board with a pattern operation ---
 * The band path (do_rectfill) builds a template band of 32 rows and hands
 * it over once per band, so a rectangle of height h pays h / 32 clip
 * passes, template uploads and expand setups. Here the whole rectangle is
 * one clip pass, and each piece goes to the board with the pattern words
 * themselves. A piece the board declines is drawn from a template band as
 * before, built on the first decline. */
struct PatCtx {
    struct RastPort *rp;
    struct FillCtx *f;           /* for the pixel path, if no memory     */
    UWORD *t;                    /* template band, or NULL until needed  */
    WORD  rows, band, words;     /* pattern rows, band rows, words a row */
    WORD  x0, y0;                /* rp coords of the rectangle           */
};

static UWORD patinv[256];        /* INVERSVID: the pattern inverted      */

static void pattern_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                       WORD ox, WORD oy, void *ctx)
{
    struct PatCtx *c = ctx;
    struct RastPort *rp = c->rp;
    struct TmplCtx t;
    WORD w = bx1 - bx0 + 1, h = by1 - by0 + 1, y, n, j, k;
    UBYTE dm = rp->DrawMode;

    if (BOARD_CAN(p->bd, pattern) && tmpl_board(p, rp, (LONG)w * h)) {
        const UWORD *pr = rp->AreaPtrn;
        ULONG fgv, bgv;
        tmpl_pens(p, rp, &fgv, &bgv);
        if (dm & INVERSVID) {
            for (j = 0; j < c->rows; j++)
                patinv[j] = (UWORD)~pr[j];
            pr = patinv;
        }
        /* the pattern is anchored at the RastPort's origin */
        if (pbm_hw_pattern(p, bx0, by0, w, h, pr, c->rows, (bx0 - ox) & 15, (by0 - oy) & (c->rows - 1),
                           fgv, bgv, !(dm & JAM2)) == PR_DONE)
            return;
    }
    if (!c->t) {
        /* the band of do_rectfill: rows from y0, rotated so bit 0 is x0 */
        UWORD sh = c->x0 & 15;
        if (!(c->t = AllocVec((ULONG)c->words * 2 * c->band, MEMF_ANY))) {
            fill_cb(p, bx0, by0, bx1, by1, ox, oy, c->f);
            return;
        }
        for (j = 0; j < c->band; j++) {
            UWORD pat = rp->AreaPtrn[(c->y0 + j) & (c->rows - 1)];
            if (sh)
                pat = (UWORD)((pat << sh) | (pat >> (16 - sh)));
            for (k = 0; k < c->words; k++)
                c->t[(LONG)j * c->words + k] = pat;
        }
    }
    /* the band is a whole number of pattern heights: any template row
     * congruent to the piece's row mod rows starts it */
    t.rp = rp;
    t.src = (const UBYTE *)c->t;
    t.srcBit = 0;
    t.srcMod = c->words * 2;
    t.tx = c->x0;
    for (y = by0; y <= by1; y += n) {
        WORD skip = (y - oy - c->y0) & (c->rows - 1);
        n = c->band - skip;
        if (n > by1 - y + 1)
            n = by1 - y + 1;
        t.ty = y - oy - skip;
        tmpl_cb(p, bx0, y, bx1, y + n - 1, ox, oy, &t);
    }
}

/* TRUE: drawn (do_rectfill's pattern case, band rows a whole number of
 * pattern heights); FALSE: the bitmap's board has no pattern operation */
static BOOL rectfill_pattern(struct RastPort *rp, struct FillCtx *f, WORD x0, WORD y0, WORD x1, WORD y1,
                             WORD rows, WORD band, WORD words)
{
    struct PBitMap *p = pbm_get(rp->BitMap);
    struct PatCtx c;
    if (!p || !BOARD_CAN(p->bd, pattern))
        return FALSE;
    c.rp = rp;
    c.f = f;
    c.t = NULL;
    c.rows = rows;
    c.band = band;
    c.words = words;
    c.x0 = x0;
    c.y0 = y0;
    clip_rp_q(rp, x0, y0, x1, y1, pattern_cb, &c, (LONG)(x1 - x0 + 1) * (y1 - y0 + 1) <= QUICK_AREA);
    if (c.t)
        FreeVec(c.t);
    return TRUE;
}

/* BltTemplate(src a0, xSrc d0, srcMod d1, rp a1, xDest d2, yDest d3,
 *             xSize d4, ySize d5) */
LONG h_BltTemplate(struct Regs *r)
{
    TRACE("BltTemplate");
    FOREIGN(h_BltTemplate, 1);
    struct RastPort *rp = (struct RastPort *)r->a[1];

    if (!rp_is_prism(rp))
        return 0;
    if (RW(4) > 0 && RW(5) > 0) {
        blit_settle();                       /* the template may still be drawn */
        blt_template(rp, (const UBYTE *)r->a[0], RW(0), RW(1), RW(2), RW(3), RW(4), RW(5));
    }
    return 1;
}

static inline UWORD glyph_index(struct TextFont *tf, UBYTE c)
{
    return (c < tf->tf_LoChar || c > tf->tf_HiChar) ? tf->tf_HiChar - tf->tf_LoChar + 1
                                                    : c - tf->tf_LoChar;
}

/* Text(rp a1, string a0, count d0) */
/* Text runs on the CALLER's stack: Workbench, IPrefs, input.device - often
 * 4 KB, already deep in Intuition and layers. A 1 KB buffer and two
 * 256-entry tables in h_Text (1.9 KB in all) overflowed it at boot on
 * Kickstart 3.1 once anything else grew; they now come from this pool
 * (tests/stack_audit.sh checks every chain). */
#define TEXT_POOL     4                 /* strings drawn at once without AllocVec */
#define TEXT_TMPL     1024              /* the template part of a pool buffer */
#define TEXT_POOLBUF  (TEXT_TMPL + 512 + 256)   /* + glyph offsets and masks (256 each) */

/* Text's template and glyph-table buffers: static (not on the caller's stack),
 * claimed under a Forbid of a few instructions and never waited for - no
 * lock is held while the template is built, so there is no lock order to
 * get wrong. More than TEXT_POOL tasks drawing at once fall back to
 * AllocVec. */
static ULONG textPool[TEXT_POOL][TEXT_POOLBUF / 4];
static UBYTE textPoolUsed[TEXT_POOL];

static UBYTE *text_buf_get(ULONG size)
{
    WORD i;
    if (size <= TEXT_POOLBUF) {
        Forbid();
        for (i = 0; i < TEXT_POOL; i++)
            if (!textPoolUsed[i]) {
                textPoolUsed[i] = 1;
                Permit();
                return (UBYTE *)textPool[i];
            }
        Permit();
    }
    return AllocVec(size, MEMF_ANY);
}

static void text_buf_put(UBYTE *b)
{
    WORD i;
    for (i = 0; i < TEXT_POOL; i++)
        if (b == (UBYTE *)textPool[i]) {
            textPoolUsed[i] = 0;
            return;
        }
    FreeVec(b);
}

/* Topaz-8-style fonts: each character's glyph byte offset, worked out the
 * first time it is drawn instead of on every call (the lookup loop was a
 * third of a 40-character string's template on the 68030). An entry is
 * (font id << 16) | byte offset, or 0xFFFF for a glyph that is not a whole
 * aligned byte; one long, so a reader never sees half of another task's
 * write, and an entry whose id is not the reader's is simply worked out
 * again. The last font drawn holds the id; another font takes a new one. */
#define GLYPH_NONE 0xffff
static ULONG glyphTab[256];
static struct TextFont *glyphFont;
static APTR glyphData, glyphLoc;
static UWORD glyphFontId, glyphNextId;

static UWORD glyph_font_id(struct TextFont *tf)
{
    UWORD id;
    Forbid();
    if (tf != glyphFont || tf->tf_CharData != glyphData || tf->tf_CharLoc != glyphLoc) {
        if (!++glyphNextId) {
            /* the ids wrapped: no entry may keep an id handed out again */
            memset(glyphTab, 0, sizeof(glyphTab));
            glyphNextId = 1;
        }
        glyphFont = tf;
        glyphData = tf->tf_CharData;
        glyphLoc = tf->tf_CharLoc;
        glyphFontId = glyphNextId;
    }
    id = glyphFontId;
    Permit();
    return id;
}

static __attribute__((noinline)) ULONG glyph_entry(struct TextFont *tf, UBYTE c, UWORD id)
{
    ULONG l = ((const ULONG *)tf->tf_CharLoc)[glyph_index(tf, c)], e;
    UWORD bo = l >> 16;
    e = ((ULONG)id << 16) | (((bo & 7) || (l & 0xffff) != 8) ? GLYPH_NONE : bo >> 3);
    glyphTab[c] = e;
    return e;
}

/* how far italic text reaches left of the pen position */
#define ITALIC_LEFT(tf) (((tf)->tf_YSize - (tf)->tf_Baseline + 1) / 2)

/* ---- soft styles, as graphics.library draws them (tools/texttest.c) ------
 * Bold ORs each glyph with itself BoldSmear pixels to the right and leaves
 * the characters where they were: only the string as a whole is that much
 * wider. Italic moves each row sideways by half its distance from the
 * baseline, rounded down - right above it, left below. Underline is the row
 * under the baseline, with a pixel left out on either side of what the
 * glyphs have in that row, so descenders stay readable. */

/* one template row of n bytes moved s pixels to the right (left if s < 0) */
static void row_shift(UBYTE *row, WORD n, WORD s)
{
    WORD i;
    if (s > 0) {
        WORD by = s >> 3, bi = s & 7;
        for (i = n - 1; i >= 0; i--) {
            UWORD v = i - by >= 0 ? row[i - by] >> bi : 0;
            if (bi && i - by - 1 >= 0)
                v |= row[i - by - 1] << (8 - bi);
            row[i] = (UBYTE)v;
        }
    } else if (s < 0) {
        WORD by = (-s) >> 3, bi = (-s) & 7;
        for (i = 0; i < n; i++) {
            UWORD v = i + by < n ? row[i + by] << bi : 0;
            if (bi && i + by + 1 < n)
                v |= row[i + by + 1] >> (8 - bi);
            row[i] = (UBYTE)v;
        }
    }
}

/* the underline over pixels [a, b) of a row of n bytes */
static void row_underline(UBYTE *row, WORD n, WORD a, WORD b)
{
    UBYTE prev = 0;
    WORD i;
    for (i = 0; i < n; i++) {
        UBYTE g = row[i], next = i + 1 < n ? row[i + 1] : 0, line = 0xff;
        UBYTE near = (g >> 1) | (g << 1) | ((prev & 1) ? 0x80 : 0) | ((next & 0x80) ? 1 : 0);
        WORD lo = i * 8, hi = lo + 8;
        if (b <= lo || a >= hi)
            line = 0;
        else {
            if (a > lo) line &= 0xff >> (a - lo);
            if (b < hi) line &= 0xff << (hi - b);
        }
        row[i] = g | (line & ~near);
        prev = g;
    }
}

/* Text is three functions on purpose. In one, the compiler shared its
 * registers and stack frame between the topaz path and the general one, and
 * a change to either moved the other: soft styles in the general path (1.5
 * beta 8) made plain topaz text 3.5% slower on the 68030 without touching a
 * line of it. Each path now has its own registers; h_Text only decides. */

/* stubs.S: the template of a string in an 8x8 font */
void text_gather8(const UBYTE *cd, const WORD *off, UBYTE *dst, ULONG count, ULONG mod);

/* Fixed 8-pixel fonts (topaz 8: Workbench, Shells, most windows) with no
 * style or extra spacing: every glyph is one byte per row at a byte offset
 * in the font data, so the template is a byte per character per row - no
 * extent pass, no shifting, rows contiguous for the chip. FALSE: not this
 * kind of string (nothing drawn). */
static __attribute__((noinline)) BOOL text_fixed8(struct RastPort *rp, struct TextFont *tf, const UBYTE *str,
                                                  WORD count, UBYTE *pool)
{
    const ULONG *loc = tf->tf_CharLoc;
    struct TmplCtx t;
    WORD i, top;
    WORD *off = (WORD *)(pool + TEXT_TMPL);     /* byte offsets, under 32 K */
    UBYTE *msk = pool + TEXT_TMPL + 512, gy;
    {
        /* each character's glyph offset from glyphTab (worked out once
         * per font and character, not per call); a separate loop from
         * the gather below - merged into it, the 68030 build kept the
         * eight row offsets on the stack and Text got 10% slower */
        const UWORD id = glyph_font_id(tf);
        for (i = 0; i < count; i++) {
            ULONG e = glyphTab[str[i]];
            if ((UWORD)(e >> 16) != id)
                e = glyph_entry(tf, str[i], id);
            if ((UWORD)e == GLYPH_NONE)
                break;
            off[i] = (UWORD)e;
        }
    }
    if (i == count) {
        const UBYTE *cd = (const UBYTE *)tf->tf_CharData;
        UBYTE *o = pool;
        if (tf->tf_YSize == 8) {
            /* topaz 8: each glyph's eight rows down its own column of the
             * template, unrolled. No offset is loaded just before it is
             * used as an index (the 68060 stalls on that), and the loop
             * runs once a character instead of once a row: copying a
             * 4-character string's template took 4.5 us instead of 9.4 on
             * the A4000's 68060 and 26 instead of 33 on a 68030 (timed
             * alone from the ROM font, 2026-10-14) */
#if defined(__mc68020__) || defined(__mc68030__) || defined(__mc68040__) || defined(__mc68060__)
            /* stubs.S: off[count] is read too (and not used) - off has 256
             * entries and the masks behind it */
            text_gather8(cd, off, o, count, tf->tf_Modulo);
#else
            const UWORD mod = tf->tf_Modulo;
            for (i = 0; i < count; i++) {
                const UBYTE *s = cd + off[i];
                UBYTE *d = o + i;
                d[0]         = s[0];
                d[count]     = s[mod];
                d[2 * count] = s[2 * mod];
                d[3 * count] = s[3 * mod];
                d[4 * count] = s[4 * mod];
                d[5 * count] = s[5 * mod];
                d[6 * count] = s[6 * mod];
                d[7 * count] = s[7 * mod];
            }
#endif
        } else {
            /* other heights (XEN 9, a Shell's own 8-wide font): a row at
             * a time, one read and one write a byte */
            for (gy = 0; gy < tf->tf_YSize; gy++, cd += tf->tf_Modulo) {
                const WORD *op = off;
                UBYTE *e = o + count;
                while (o < e)
                    *o++ = cd[*op++];
            }
        }
        goto drawn;
    }
    for (i = 0; i < count; i++) {
        ULONG l = loc[glyph_index(tf, str[i])];
        UWORD bo = l >> 16, bw = l & 0xffff;
        if ((bo & 7) || bw > 8)
            break;
        off[i] = bo >> 3;
        msk[i] = (UBYTE)(0xff00 >> bw);
    }
    if (i == count) {
        const UBYTE *cd = (const UBYTE *)tf->tf_CharData;
        UBYTE *o = pool;
        /* glyphs narrower than a byte (whole-byte ones went above) */
        for (gy = 0; gy < tf->tf_YSize; gy++, cd += tf->tf_Modulo)
            for (i = 0; i < count; i++)
                *o++ = cd[off[i]] & msk[i];
    drawn:
        top = rp->cp_y - tf->tf_Baseline;
        t.rp = rp;
        t.src = pool;
        t.srcBit = 0;
        t.srcMod = count;
        t.tx = rp->cp_x;
        t.ty = top;
        clip_rp_q(rp, t.tx, top, rp->cp_x + count * 8 - 1, top + tf->tf_YSize - 1, tmpl_cb,
                  &t, (LONG)count * 8 * tf->tf_YSize <= QUICK_AREA);
        rp->cp_x += count * 8;
        return TRUE;
    }
    return FALSE;
}

/* any font, style and spacing: the string as one 1-bit template */
static __attribute__((noinline)) void text_general(struct RastPort *rp, struct TextFont *tf, const UBYTE *str,
                                                   WORD count, UBYTE *pool, UBYTE style)
{
    WORD i, smear, x0, x1, width, cx, top, itl, itr = 0;
    const ULONG *loc = tf->tf_CharLoc;
    const WORD *space = tf->tf_CharSpace, *kern = tf->tf_CharKern;
    UBYTE *stackbuf = pool, *tmpl;
    ULONG tbpr, size;
    struct TmplCtx t;

    smear = (style & FSF_BOLD) ? (tf->tf_BoldSmear ? tf->tf_BoldSmear : 1) : 0;

    /* extent: the advance [0, width) plus any glyph overhang. A character
     * advances by its kern AND its space, as graphics.library's Text and
     * TextLength count it: the kern only for placing the glyph drew kerned
     * fonts narrower than TextLength said, and a program that clears or
     * puts its cursor by TextLength (Amelinium's address bar) left old
     * pixels behind (issue #25). */
    x0 = 0;
    x1 = 0;
    cx = 0;
    for (i = 0; i < count; i++) {
        UWORD idx = glyph_index(tf, str[i]);
        WORD k = kern ? kern[idx] : 0, gx = cx + k, gw = (loc[idx] & 0xffff) + smear;
        if (gx < x0) x0 = gx;
        if (gx + gw > x1) x1 = gx + gw;
        cx += k + (space ? space[idx] : tf->tf_XSize) + rp->TxSpacing;
    }
    width = cx;
    /* the smear widens the string once, at its end */
    if (width + smear > x1) x1 = width + smear;
    /* a font that runs from right to left: the pen ends left of where it
     * began, and the ROM's extent has its places in it as well */
    if (width < x0) x0 = width;
    if (style & FSF_ITALIC) {
        /* as far as the top row leans right and the bottom row left */
        itr = tf->tf_Baseline / 2;
        itl = ITALIC_LEFT(tf);
        x0 -= itl;
        x1 += itr;
    }
    if (x1 <= x0) {
        rp->cp_x += width;
        text_buf_put(pool);
        return;
    }

    /* the string as one 1-bit template, origin at x0 */
    tbpr = ((x1 - x0 + 7) >> 3) + 4;          /* fast glyph path writes 4 bytes */
    size = tbpr * tf->tf_YSize;
    if (size <= TEXT_TMPL)
        tmpl = stackbuf;
    else if (!(tmpl = AllocVec(size, MEMF_ANY))) {
        text_buf_put(pool);
        return;
    }
    memset(tmpl, 0, size);
    cx = 0;
    for (i = 0; i < count; i++) {
        UWORD idx = glyph_index(tf, str[i]), bitoff = loc[idx] >> 16, bitw = loc[idx] & 0xffff, gy;
        WORD k = kern ? kern[idx] : 0, gx = cx + k - x0;
        if (!bitw)
            ;
        else if (bitw <= 24 && !smear) {
            /* the common case: a glyph row is one unaligned long read,
             * masked, shifted into place and ORed as four bytes */
            const UBYTE *grow = (const UBYTE *)tf->tf_CharData + (bitoff >> 3);
            UBYTE *trow = tmpl + (gx >> 3);
            ULONG keep = 0xffffffffUL << (32 - bitw);
            UBYTE ss = bitoff & 7, ds = gx & 7;
            for (gy = 0; gy < tf->tf_YSize; gy++, grow += tf->tf_Modulo, trow += tbpr) {
                ULONG v = ((*(const ULONG *)grow << ss) & keep) >> ds;
                if (!v)
                    continue;
                trow[0] |= v >> 24; trow[1] |= v >> 16; trow[2] |= v >> 8; trow[3] |= v;
            }
        } else {
            for (gy = 0; gy < tf->tf_YSize; gy++) {
                const UBYTE *grow = (const UBYTE *)tf->tf_CharData + (ULONG)gy * tf->tf_Modulo;
                UBYTE *trow = tmpl + gy * tbpr;
                WORD s;
                for (s = 0; s <= smear; s++)
                    or_bits(trow, gx + s, grow, bitoff, bitw);
            }
        }
        cx += k + (space ? space[idx] : tf->tf_XSize) + rp->TxSpacing;
    }
    if (style & FSF_ITALIC) {
        WORD gy;
        for (gy = 0; gy < tf->tf_YSize; gy++) {
            WORD d = tf->tf_Baseline - gy;
            row_shift(tmpl + gy * tbpr, tbpr, d >= 0 ? d / 2 : -((1 - d) / 2));
        }
    }
    /* over the whole extent, as the ROM: with negative spacing or kerning
     * the last letter reaches past the pen, and the line goes with it */
    if ((style & FSF_UNDERLINED) && tf->tf_Baseline + 1 < tf->tf_YSize)
        row_underline(tmpl + (tf->tf_Baseline + 1) * tbpr, tbpr, 0, x1 - x0);

    top = rp->cp_y - tf->tf_Baseline;
    t.rp = rp;
    t.src = tmpl;
    t.srcBit = 0;
    t.srcMod = tbpr;
    t.tx = rp->cp_x + x0;
    t.ty = top;
    clip_rp_q(rp, t.tx, top, rp->cp_x + x1 - 1, top + tf->tf_YSize - 1, tmpl_cb, &t,
              (LONG)(x1 - x0) * tf->tf_YSize <= QUICK_AREA);
    if (tmpl != stackbuf)
        FreeVec(tmpl);
    text_buf_put(pool);
    rp->cp_x += width;
}

/* ---- colour fonts ---------------------------------------------------------
 * A ColorTextFont has a picture of its letters for each of ctf_Depth planes;
 * a pixel's colour is its bits in them. What graphics.library makes of that
 * (measured, tools/romtest.c), a plane of the picture at a time:
 *   - the planes the font has get the colour's bits, the others the pen's
 *     where the pixel is "the pen's": with CTF_MAPCOLOR the pixels of colour
 *     ctf_FgColor, and the underline;
 *   - JAM1 clears what has a colour (inverse text: what has not all bits) and
 *     ORs the planes in, JAM2 replaces, COMPLEMENT inverts with them,
 *     COMPLEMENT with JAM2 inverts the rectangle; INVERSVID inverts the planes.
 * Here that is worked out per pixel on the pen and written where it changes
 * the picture. Rare and slow: titling fonts in a paint program. */
struct CTextCtx {
    struct RastPort *rp;
    const UBYTE *planes;         /* d templates of rows * bpr bytes, one after the other */
    const UBYTE *line;           /* the underline's row, or NULL             */
    ULONG bpr, size;
    WORD tx, ty, lineRow;
    UBYTE d, fg;                 /* planes, ctf_FgColor                      */
    BOOL map;
};

static void ctext_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                     WORD ox, WORD oy, void *ctx)
{
    struct CTextCtx *c = ctx;
    struct RastPort *rp = c->rp;
    struct Surf s;
    UBYTE dm = rp->DrawMode & 7, mask = rp->Mask, pen = rp->FgPen, d = c->d;
    UBYTE dmask = (UBYTE)((1 << d) - 1), up = (UBYTE)~dmask, zero = up & ~pen;
    BOOL not = (dm & INVERSVID) != 0;
    WORD y, w = bx1 - bx0 + 1;

    if (w > MAXW) w = MAXW;
    surf_from(p->bm, p, &s);
    for (y = by0; y <= by1; y++) {
        LONG ry = y - oy - c->ty, bit0 = bx0 - ox - c->tx;
        const UBYTE *base = c->planes + ry * c->bpr;
        const UBYTE *lrow = (c->line && ry == c->lineRow) ? c->line : NULL;
        WORD x, run = -1;
        surf_read(&s, bx0, y, w, rowB);
        for (x = 0; x < w; x++) {
            LONG bit = bit0 + x;
            UBYTE col = 0, k, old = rowB[x], val, src, nw;
            BOOL u, mm, any;
            for (k = 0; k < d; k++)
                if (base[k * c->size + (bit >> 3)] & (0x80 >> (bit & 7)))
                    col |= 1 << k;
            u = lrow && (lrow[bit >> 3] & (0x80 >> (bit & 7))) && !col;
            mm = (c->map && col == c->fg) || u;
            val = mm ? (pen & dmask) : col;
            any = not ? ((~val & dmask) != 0) : (val != 0);
            if (d < 8) {
                UBYTE v = pen >> d;
                if (!not) { if (v && mm) any = TRUE; }
                else if (v != (UBYTE)(0xff >> d) || !mm) any = TRUE;
            }
            /* nothing mapped to nothing: not there at all */
            if (!not && !c->fg && !pen && mm && !u)
                any = FALSE;
            src = (val | (mm ? up : 0)) & ~zero;
            if (not) src = ~src;
            if ((dm & (JAM2 | COMPLEMENT)) == (JAM2 | COMPLEMENT)) nw = ~old;
            else if (dm & COMPLEMENT)                              nw = old ^ src;
            else if (dm & JAM2)                                    nw = src;
            else                                                   nw = (any ? 0 : old) | src;
            nw = (old & ~mask) | (nw & mask);
            rowC[x] = nw;
            /* only what changes is written: on a true colour screen the
             * rest is not a pen's colour to begin with */
            if (nw != old) {
                if (run < 0) run = x;
            } else if (run >= 0) {
                surf_write(&s, bx0 + run, y, x - run, rowC + run, 0xff);
                run = -1;
            }
        }
        if (run >= 0)
            surf_write(&s, bx0 + run, y, w - run, rowC + run, 0xff);
    }
}

static __attribute__((noinline)) void text_colour(struct RastPort *rp, struct TextFont *tf, const UBYTE *str,
                                                  WORD count, UBYTE style)
{
    const struct ColorTextFont *cf = (const struct ColorTextFont *)tf;
    const ULONG *loc = tf->tf_CharLoc;
    const WORD *space = tf->tf_CharSpace, *kern = tf->tf_CharKern;
    WORD i, smear, x0 = 0, x1 = 0, cx = 0, width, top, gy;
    UBYTE d = cf->ctf_Depth > 8 ? 8 : cf->ctf_Depth, pl, *buf;
    ULONG tbpr, size;
    struct CTextCtx c;

    smear = (style & FSF_BOLD) ? (tf->tf_BoldSmear ? tf->tf_BoldSmear : 1) : 0;
    /* the extent, as text_general's */
    for (i = 0; i < count; i++) {
        UWORD idx = glyph_index(tf, str[i]);
        WORD k = kern ? kern[idx] : 0, gx = cx + k, gw = (loc[idx] & 0xffff) + smear;
        if (gx < x0) x0 = gx;
        if (gx + gw > x1) x1 = gx + gw;
        cx += k + (space ? space[idx] : tf->tf_XSize) + rp->TxSpacing;
    }
    width = cx;
    if (width + smear > x1) x1 = width + smear;
    if (width < x0) x0 = width;
    if (style & FSF_ITALIC) {
        x0 -= ITALIC_LEFT(tf);
        x1 += tf->tf_Baseline / 2;
    }
    rp->cp_x += width;
    if (x1 <= x0 || !d)
        return;
    tbpr = ((x1 - x0 + 7) >> 3) + 2;
    size = tbpr * tf->tf_YSize;
    if (!(buf = AllocVec(size * d + tbpr, MEMF_ANY | MEMF_CLEAR)))
        return;
    for (pl = 0; pl < d; pl++) {
        const UBYTE *data = cf->ctf_CharData[pl];
        UBYTE *tmpl = buf + pl * size;
        if (!data)
            continue;
        cx = 0;
        for (i = 0; i < count; i++) {
            UWORD idx = glyph_index(tf, str[i]), bitoff = loc[idx] >> 16, bitw = loc[idx] & 0xffff;
            WORD k = kern ? kern[idx] : 0, gx = cx + k - x0, sm;
            for (gy = 0; bitw && gy < tf->tf_YSize; gy++)
                for (sm = 0; sm <= smear; sm++)
                    or_bits(tmpl + gy * tbpr, gx + sm, data + (ULONG)gy * tf->tf_Modulo, bitoff, bitw);
            cx += k + (space ? space[idx] : tf->tf_XSize) + rp->TxSpacing;
        }
        if (style & FSF_ITALIC)
            for (gy = 0; gy < tf->tf_YSize; gy++) {
                WORD dd = tf->tf_Baseline - gy;
                row_shift(tmpl + gy * tbpr, tbpr, dd >= 0 ? dd / 2 : -((1 - dd) / 2));
            }
    }
    c.line = NULL;
    c.lineRow = tf->tf_Baseline + 1;
    if ((style & FSF_UNDERLINED) && c.lineRow < tf->tf_YSize) {
        /* under the letters of all colours together */
        UBYTE *line = buf + size * d;
        ULONG b;
        for (pl = 0; pl < d; pl++)
            for (b = 0; b < tbpr; b++)
                line[b] |= buf[pl * size + c.lineRow * tbpr + b];
        row_underline(line, tbpr, 0, x1 - x0);
        c.line = line;
    }
    top = rp->cp_y - tf->tf_Baseline;
    c.rp = rp;
    c.planes = buf;
    c.bpr = tbpr;
    c.size = size;
    c.tx = rp->cp_x - width + x0;
    c.ty = top;
    c.d = d;
    c.fg = cf->ctf_FgColor;
    c.map = (cf->ctf_Flags & CTF_MAPCOLOR) && c.fg >= cf->ctf_Low && c.fg <= cf->ctf_High && !(c.fg >> d);
    clip_rp(rp, c.tx, top, c.tx + (x1 - x0) - 1, top + tf->tf_YSize - 1, ctext_cb, &c);
    FreeVec(buf);
}

/* Text(rp a1, string a0, count d0) */
LONG h_Text(struct Regs *r)
{
    TRACE("Text");
    FOREIGN(h_Text, 1);
    struct RastPort *rp = (struct RastPort *)r->a[1];
    const UBYTE *str = (const UBYTE *)r->a[0];
    WORD count = (WORD)r->d[0];
    struct TextFont *tf;
    /* The caller's stack (Workbench, IPrefs, input.device: often 4 KB,
     * already deep in Intuition and layers) is no place for the 1.8 KB of
     * template and glyph tables this used to keep there - it overflowed at
     * boot on Kickstart 3.1. They come from the static pool (text_buf_get:
     * claimed without waiting, AllocVec when all are taken). */
    UBYTE style, *pool;

    if (!rp_is_prism(rp))
        return 0;
    if (!(tf = rp->Font) || count <= 0)
        return 1;
    if (tf->tf_Style & FSF_COLORFONT) {
        text_colour(rp, tf, str, count, rp->AlgoStyle & ~tf->tf_Style);
        return 1;
    }
    if (!(pool = text_buf_get(TEXT_POOLBUF)))
        return 1;
    style = rp->AlgoStyle & ~tf->tf_Style;
    if (tf->tf_XSize == 8 && !(tf->tf_Flags & FPF_PROPORTIONAL) && !tf->tf_CharKern && !tf->tf_CharSpace &&
        !style && !rp->TxSpacing && count <= 256 && (ULONG)count * tf->tf_YSize + 4 <= TEXT_TMPL &&
        text_fixed8(rp, tf, str, count, pool)) {
        text_buf_put(pool);
        return 1;
    }
    text_general(rp, tf, str, count, pool, style);
    return 1;
}

/* ---- bitmap blits --------------------------------------------------- */

/* BltBitMap(src a0, xSrc d0, ySrc d1, dst a1, xDest d2, yDest d3,
 *           xSize d4, ySize d5, minterm d6, mask d7, tempA a2) -> planes */
LONG h_BltBitMap(struct Regs *r)
{
    TRACE("BltBitMap");
    struct BitMap *sb = (struct BitMap *)r->a[0], *db = (struct BitMap *)r->a[1];
    struct Surf s, d;

    /* ours on either side - or planar out of the blitter's reach on either
     * side: then the CPU does it, planes to planes */
    if (!sb || !db || (!pbm_get(sb) && !pbm_get(db) && !bm_foreign(sb) && !bm_foreign(db)))
        return 0;
    surf_of(sb, &s);
    surf_of(db, &d);
    if (dbgOn) dbg("BltBitMap: src %s bpp %lu depth %lu -> dst %s bpp %lu depth %lu, %ldx%ld mt %02lx mask %02lx\n",
        s.pix ? "chunky" : "planar", (ULONG)s.bpp, (ULONG)sb->Depth,
        d.pix ? "chunky" : "planar", (ULONG)d.bpp, (ULONG)db->Depth,
        (LONG)RW(4), (LONG)RW(5), (ULONG)(UBYTE)r->d[6], (ULONG)(UBYTE)r->d[7]);
    if (!s.pix || !d.pix)
        blit_settle();                       /* a planar side: let the blitter finish with it */
    ObtainSemaphore(&lock);
    prismActivity++;
    pixelGen++;
    /* again under the lock: VRAM paging may have moved either bitmap
     * while this task waited (a screen coming to the front) */
    surf_of(sb, &s);
    surf_of(db, &d);
    SW_CLEAR(s.p, RW(0), RW(1), RW(0) + RW(4) - 1, RW(1) + RW(5) - 1);
    SW_CLEAR(d.p, RW(2), RW(3), RW(2) + RW(4) - 1, RW(3) + RW(5) - 1);
    if (d.p) d.p->modified = prismActivity;
    blit(&s, RW(0), RW(1), &d, RW(2), RW(3), RW(4), RW(5), (UBYTE)r->d[6], (UBYTE)r->d[7]);
    UNLOCK();
    r->d[0] = 8;
    return 1;
}

/* The source pixel that destination pixel i shows, scaling by sf:df, as
 * the ROM and Picasso96 pick it: (i * sf + c) / df, with the phase c at
 * (sf - 1) / 2 when enlarging and df / 2 when reducing. Truncating
 * (c = 0) picks other pixels at fractional ratios: at 2:5 it took
 * columns 0, 2, 5, 7 where the ROM takes 0, 3, 5, 8. */
static ULONG scale_src(ULONG i, ULONG sf, ULONG df)
{
    return (i * sf + (sf < df ? (sf - 1) / 2 : df / 2)) / df;
}

/* BitMapScale between two chunky bitmaps of one format, a row at a time.
 * Pixel by pixel, every destination pixel was a read and a write of its
 * own straight in VRAM: on a Zorro II card each a bus cycle, the read with
 * wait states, so P96Speed's 32x32 to 128x128 took 16,384 of each (34 a
 * second on an A2000, where a Picasso II+ does 39). Now each source row is
 * read once, in longwords, into fast RAM, each destination row is made
 * there and written in longwords, and a row that repeats the one above
 * reuses it. Where the destination's repeats are regular (n rows from
 * each source row, as in an upscale by a whole factor), the board copies
 * them on the card (pbm_hw_copy_rows) and only one row in n crosses the
 * bus. scaleIn and scaleOut are shared: used under the lock. */
static ULONG scaleIn[MAXW + 2], scaleOut[MAXW + 2];

struct ScaleJob {
    const struct Surf *s, *d;
    LONG sx, sy0, sw, sh, dx0, dy0, dw;
    ULONG ys, yd;
    LONG lastSy;                 /* the source row scaleOut holds, -1: none */
};

static LONG scale_row_src(const struct ScaleJob *j, LONG y)
{
    ULONG sy = scale_src(y, j->ys, j->yd);
    return (sy >= (ULONG)j->sh ? j->sh - 1 : (LONG)sy) + j->sy0;
}

/* destination row y (from 0) from its source row: read and made only when
 * the source row changed */
static void scale_put(struct ScaleJob *j, LONG y, const UWORD *col)
{
    LONG sy = scale_row_src(j, y), x, dw = j->dw;
    UBYTE bpp = j->s->bpp;
    UBYTE *dp = j->d->pix + (ULONG)(j->dy0 + y) * j->d->bpr + (ULONG)j->dx0 * bpp;
    /* scaleOut's bytes start at dp's alignment, so copy_row moves longwords
     * both sides (CopyMem with equal alignments) */
    UBYTE *out = (UBYTE *)scaleOut + ((ULONG)dp & 3);
    if (sy != j->lastSy) {
        const UBYTE *sp = j->s->pix + (ULONG)sy * j->s->bpr + (ULONG)j->sx * bpp;
        const ULONG *sl = (const ULONG *)((ULONG)sp & ~3UL);
        const UBYTE *in = (const UBYTE *)scaleIn + ((ULONG)sp & 3);
        ULONG *il = scaleIn, k;
        /* the source row in aligned longwords: one bus cycle pair each
         * from a card (an aligned long never runs past an allocation) */
        for (k = (((ULONG)sp & 3) + (ULONG)j->sw * bpp + 3) >> 2; k; k--)
            *il++ = *sl++;
        if (bpp == 1) {
            for (x = 0; x < dw; x++) out[x] = in[col[x]];
        } else if (bpp == 2) {
            /* a pixel is one word move, as in the pixel loop this replaced:
             * byte by byte, 16-bit scaling was a fifth slower than before
             * on the 68030 (PrismBench, 2026-12-18). The 68020 and later
             * move words and longs at any address. */
            copyrow_word *o = (copyrow_word *)out;
            const copyrow_word *q = (const copyrow_word *)in;
            for (x = 0; x < dw; x++)
                o[x] = q[col[x]];
        } else if (bpp == 4) {
            copyrow_long *o = (copyrow_long *)out;
            const copyrow_long *q = (const copyrow_long *)in;
            for (x = 0; x < dw; x++)
                o[x] = q[col[x]];
        } else {
            UBYTE *o = out;
            for (x = 0; x < dw; x++, o += 3) {
                const UBYTE *q = in + (ULONG)col[x] * 3;
                o[0] = q[0]; o[1] = q[1]; o[2] = q[2];
            }
        }
        j->lastSy = sy;
    }
    copy_row(out, dp, (ULONG)dw * bpp);
}

/* BitMapScale(bitScaleArgs a0): a rectangle of one bitmap into another at
 * a different size (nearest pixel, as the ROM does it). The ROM works on
 * the planes with the blitter, which for a Prism bitmap are the dummy
 * plane: Lupe, a screen magnifier, copied a piece of the screen into a
 * friend bitmap, scaled that up five times and showed black. */
LONG h_BitMapScale(struct Regs *r)
{
    TRACE("BitMapScale");
    struct BitScaleArgs *a = (struct BitScaleArgs *)r->a[0];
    struct BitMap *sb, *db;
    struct Surf s, d;
    ULONG xs, ys, xd, yd;
    LONG sw, sh, dw, dh, dx0, dy0, x, y;
    static UWORD col[MAXW];

    if (!a || !(sb = a->bsa_SrcBitMap) || !(db = a->bsa_DestBitMap) ||
        (!pbm_get(sb) && !pbm_get(db) && !bm_foreign(sb) && !bm_foreign(db)))
        return 0;
    xs = a->bsa_XSrcFactor; ys = a->bsa_YSrcFactor;
    xd = a->bsa_XDestFactor; yd = a->bsa_YDestFactor;
    if (!xs || !ys || !xd || !yd)
        return 0;
    /* the sizes it reports back are ScalerDiv()'s: rounded to nearest when
     * it makes larger; when smaller the ROM adds "source factor - 1 - half
     * the other" instead, so a result is never 0 and often one more than
     * the nearest (4 pixels at 3:1 are 2). Programs size their bitmap
     * with ScalerDiv first. */
    dw = (a->bsa_SrcWidth * xd + (xd < xs ? xs - 1 - xd / 2 : xs / 2)) / xs;
    dh = (a->bsa_SrcHeight * yd + (yd < ys ? ys - 1 - yd / 2 : ys / 2)) / ys;
    a->bsa_DestWidth = dw;
    a->bsa_DestHeight = dh;
    surf_of(sb, &s);
    surf_of(db, &d);
    if (dbgOn) dbg("BitMapScale: %ux%u at %u,%u (%s bpp %lu) -> %ldx%ld at %u,%u (%s bpp %lu)\n",
        a->bsa_SrcWidth, a->bsa_SrcHeight, a->bsa_SrcX, a->bsa_SrcY,
        s.pix ? "chunky" : "planar", (ULONG)s.bpp, dw, dh, a->bsa_DestX, a->bsa_DestY,
        d.pix ? "chunky" : "planar", (ULONG)d.bpp);
    sw = a->bsa_SrcWidth; sh = a->bsa_SrcHeight;
    if (a->bsa_SrcX + sw > s.w) sw = s.w - a->bsa_SrcX;
    if (a->bsa_SrcY + sh > s.h) sh = s.h - a->bsa_SrcY;
    if (sw > MAXW) sw = MAXW;
    dx0 = a->bsa_DestX; dy0 = a->bsa_DestY;
    if (dx0 + dw > d.w) dw = d.w - dx0;
    if (dy0 + dh > d.h) dh = d.h - dy0;
    if (dw > MAXW) dw = MAXW;
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0)
        return 1;
    if (!s.pix || !d.pix)
        blit_settle();                       /* a planar side: let the blitter finish with it */
    ObtainSemaphore(&lock);
    prismActivity++;
    pixelGen++;
    surf_of(sb, &s);                         /* again under the lock (VRAM paging) */
    surf_of(db, &d);
    SW_CLEAR(s.p, a->bsa_SrcX, a->bsa_SrcY, a->bsa_SrcX + sw - 1, a->bsa_SrcY + sh - 1);
    SW_CLEAR(d.p, dx0, dy0, dx0 + dw - 1, dy0 + dh - 1);
    if (d.p) d.p->modified = prismActivity;
    /* which source column each destination column shows (col[] is shared:
     * filled under the lock) */
    for (x = 0; x < dw; x++) {
        ULONG c = scale_src(x, xs, xd);
        col[x] = c < (ULONG)sw ? c : sw - 1;
    }
    if (s.p && s.p->inVram && s.p->bd->waitBlit)
        s.p->bd->waitBlit(s.p->bd);
    if (d.p && d.p->inVram && d.p->bd->waitBlit)
        d.p->bd->waitBlit(d.p->bd);
    if (s.pix && d.pix && s.bpp == d.bpp && s.fmt == d.fmt) {
        /* the same chunky format: pixels as they are, a row at a time */
        struct ScaleJob j;
        LONG y1 = 0, n = 0, k = 0, pass;
        j.s = &s; j.d = &d; j.sx = a->bsa_SrcX; j.sy0 = a->bsa_SrcY; j.sw = sw; j.sh = sh;
        j.dx0 = dx0; j.dy0 = dy0; j.dw = dw; j.ys = ys; j.yd = yd;
        /* regular repeats: from y1 (where the second source row starts), k
         * runs of n rows each; rows outside them are written by the CPU.
         * Not when the two bitmaps are one (the order of reads and writes
         * stays the pixel loop's). */
        if (d.p && d.p != s.p && dh >= 4) {
            LONG first = scale_row_src(&j, 0), y, r;
            for (y1 = 1; y1 < dh && scale_row_src(&j, y1) == first; y1++)
                ;
            for (y = y1, n = 0; y < dh && scale_row_src(&j, y) == scale_row_src(&j, y1); y++)
                n++;
            for (y = y1; n >= 2 && y + n <= dh; y += n) {
                LONG sr = scale_row_src(&j, y);
                for (r = 1; r < n && scale_row_src(&j, y + r) == sr; r++)
                    ;
                if (r != n || (y + n < dh && scale_row_src(&j, y + n) == sr))
                    break;
                k++;
            }
            if (n < 2 || k < 2)
                k = 0;
        }
        for (pass = 0; pass < 2; pass++) {
            j.lastSy = -1;
            for (y = 0; y < dh; y++) {
                BOOL rep = k && y >= y1 && y < y1 + n * k && (y - y1) % n;
                if (rep == !pass)
                    continue;
                scale_put(&j, y, col);
            }
            if (!k || pass || pbm_hw_copy_rows(d.p, (UWORD)dx0, (UWORD)dw, (UWORD)(dy0 + y1),
                                               (UWORD)n, (UWORD)k) == PR_DONE)
                break;
            if (d.p->bd->waitBlit)                   /* a copy may have started */
                d.p->bd->waitBlit(d.p->bd);
        }
    } else for (y = 0; y < dh; y++) {
        ULONG sy = scale_src(y, ys, yd);
        if (sy >= (ULONG)sh) sy = sh - 1;
        sy += a->bsa_SrcY;
        if (d.bpp >= 2) {
            /* into direct colour: through 0x00RRGGBB */
            UBYTE *dp = d.pix + (ULONG)(dy0 + y) * d.bpr + (ULONG)dx0 * d.bpp;
            surf_rgb(&s, a->bsa_SrcX, sy, sw, rgbRow, s.rgbTab ? s.rgbTab : d.rgbTab);
            for (x = 0; x < dw; x++, dp += d.bpp)
                pf_put(d.fmt, rgbRow[col[x]], dp);
        } else {
            /* pens (planar or chunky) */
            surf_read(&s, a->bsa_SrcX, sy, sw, rowA);
            for (x = 0; x < dw; x++)
                rowB[x] = rowA[col[x]];
            surf_write(&d, dx0, dy0 + y, dw, rowB, 0xff);
        }
    }
    UNLOCK();
    return 1;
}

struct BlitCtx {
    struct Surf src;
    struct BitMap *srcbm;        /* read src again under the lock (NULL: a buffer) */
    WORD sx, sy;                 /* source (0,0) of the rp destination ... */
    WORD dx, dy;                 /* ... which is at rp (dx, dy)            */
    UBYTE mt, mask;
    const UBYTE *amask;          /* BltMaskBitMapRastPort mask plane      */
};

/* A mask plane is in chip RAM, where every byte read is a bus cycle, and
 * looking at it bit by bit there took most of a masked blit's time (64x32
 * from a friend bitmap: 1,670 a second against 37,600 unmasked on a 68060
 * with a ZZ9000, issue #49). So a row's bytes are read once, as longs,
 * into fast RAM and looked at there.
 *
 * mask_load: the bytes holding n mask bits from bit x0 of mrow into buf;
 * returns how many longs. Whole longs, then the last bytes one by one
 * with zeros after them: never a byte past the row. */
static ULONG maskRowA[MAXW / 32 + 2], maskRowB[MAXW / 32 + 2];
static ULONG *maskCur = maskRowA, *maskAlt = maskRowB;   /* the row last scanned, and a spare */
static WORD mask_load(const UBYTE *mrow, WORD x0, WORD n, ULONG *buf)
{
    const UBYTE *s = mrow + (x0 >> 3);
    WORD nb = ((x0 & 7) + n + 7) >> 3;
    ULONG *d = buf;
    for (; nb >= 4; nb -= 4, s += 4)
        *d++ = *(const ULONG *)s;
    if (nb) {
        ULONG v = 0;
        WORD sh = 24;
        for (; nb; nb--, sh -= 8)
            v |= (ULONG)*s++ << sh;
        *d++ = v;
    }
    return d - buf;
}

/* The set stretches of the n mask bits loaded from bit x0, as start/length
 * pairs (from 0) in runs; returns how many. Found a long at a time: the
 * next bit that differs from the one before. */
static WORD mask_scan(const ULONG *buf, WORD x0, WORD n, WORD *runs)
{
    WORD o = x0 & 7, end = o + n, pos = o, nr = 0, start = 0;
    ULONG in = 0;                        /* all ones inside a run */
    while (pos < end) {
        WORD i = pos >> 5, t;
        ULONG v = (buf[i] ^ in) & (0xffffffffUL >> (pos & 31));
        if (!v) {
            pos = (i + 1) << 5;
            continue;
        }
        t = (i << 5) + __builtin_clzl(v);
        if (t >= end)
            break;
        if (in) {
            runs[nr * 2] = start; runs[nr * 2 + 1] = t - o - start; nr++;
        } else
            start = t - o;
        in = ~in;
        pos = t;
    }
    if (in) { runs[nr * 2] = start; runs[nr * 2 + 1] = n - start; nr++; }
    return nr;
}

static WORD mask_runs(const UBYTE *mrow, WORD x0, WORD n, WORD *runs)
{
    mask_load(mrow, x0, n, maskCur);
    return mask_scan(maskCur, x0, n, runs);
}

static WORD maskRuns[MAXW + 2], maskRuns2[MAXW + 2];
/* below this many bytes a run is quicker copied by the CPU than set up on
 * the board's blitter (a 64-pixel 8-bit row alone was slower on the
 * Picasso II, 2026-10-20) */
#define MASK_HW_BYTES 256
/* and below this many pixels a band of planes is quicker converted here */
#define MASK_HW_PLANAR 256

/* How far apart BltMaskBitMapRastPort takes the mask's rows when the source
 * is interleaved: the source's BytesPerRow (the mask is interleaved like it),
 * but from OS 3.1.4 on one plane's row if the source is a bitmap AllocBitMap
 * made interleaved. Programs expect what the system they run on does, so ask
 * it once, before the patches are in: a blit of set bits through a mask with
 * the second row set, if rows are a plane apart. */
static BOOL maskPlaneRows;

void mask_probe(void)
{
    struct BitMap *s = AllocBitMap(16, 4, 2, BMF_INTERLEAVED, NULL), *d = AllocBitMap(16, 4, 1, BMF_CLEAR, NULL);
    UWORD row = s ? plane_row(s) : 0;
    UBYTE *m = AllocMem(4 * 2 * 16, MEMF_CHIP | MEMF_CLEAR);
    struct RastPort rp;

    if (s && d && m && row <= 16 && row < s->BytesPerRow) {
        memset(s->Planes[0], 0xff, s->BytesPerRow * 4);
        memset(m + row, 0xff, 2);
        InitRastPort(&rp);
        rp.BitMap = d;
        BltMaskBitMapRastPort(s, 0, 0, &rp, 0, 0, 16, 4, 0xe0, m);
        WaitBlit();
        maskPlaneRows = d->Planes[0][d->BytesPerRow] != 0;
    }
    dbg("masks of interleaved bitmaps: rows %s apart\n", maskPlaneRows ? "a plane" : "all planes");
    if (m) FreeMem(m, 4 * 2 * 16);
    if (d) FreeBitMap(d);
    if (s) FreeBitMap(s);
}

/* The masked part of blit_cb, out of line: inlined it made blit_cb's
 * frame 64 bytes bigger on every blit's path, past the stack budget
 * (tests/stack_audit.sh). */
static __attribute__((noinline)) void blit_masked(struct BlitCtx *b, struct PBitMap *p,
                                                  const struct Surf *dp, WORD sx, WORD sy,
                                                  WORD bx0, WORD by0, WORD w, WORD h)
{
    struct Surf d = *dp;
    WORD y, x;
    ULONG mbpr;
    BOOL direct;
    UBYTE planes;

    /* Masked: the mask plane has one plane's worth of rows - the source's
     * plane stride if planar (but see mask_probe), the planar row size of its
     * width if chunky.
     * The documented "copy through mask" minterm
     * (ABC|ABNC|ANBC) = 0xE0 means copy, and the documented "invert through
     * mask" minterm ANBC = 0x20 writes the inverted source (icon.library's
     * selected image without one of its own: as a minterm on the cleared
     * area it would leave an empty box). Only the source's planes are
     * written, as on a native screen (src_planes). */
    direct = b->src.bpp >= 2;
    planes = src_planes(&b->src);
    mbpr = b->src.pix ? (((ULONG)b->src.w + 15) >> 4) << 1 : b->src.bpr;
    if (!b->src.pix && mbpr != b->src.bm->BytesPerRow &&
        !(maskPlaneRows && (GetBitMapAttr(b->src.bm, BMA_FLAGS) & BMF_INTERLEAVED)))
        mbpr = b->src.bm->BytesPerRow;
    if (w > MAXW) w = MAXW;
    if (((b->mt & 0xf0) == 0xe0 || (b->mt & 0xf0) == 0xc0) &&
        (d.bpp >= 2 || (b->mask == 0xff && (direct || planes == 0xff)))) {
        /* A copy through the mask (icons): the mask in runs, the source read
         * over the span they cover, and only the runs written - the
         * destination is never read back from the board */
        WORD lo = sx < 0 ? -sx : 0, hi = b->src.w - sx, k;
        WORD y0 = sy < 0 ? -sy : 0, y1 = h;
        /* a source in the same board's memory, in the screen's format (a
         * bitmap made with the screen as friend): the runs go to the board's
         * copy, rows with the same runs as one rectangle */
        BOOL hw = b->src.pix && b->src.p && b->src.p != p && b->src.bpp == d.bpp &&
                  b->src.fmt == d.fmt && HW_OK(b->src.p);
        /* planes, and a board that draws them itself (blit() asks it the
         * same way): the big bands go to its planar blit - the conversion
         * to pens on the CPU is most of a masked blit from planes */
        BOOL hwp = !b->src.pix && p && (d.bpp != 2 || d.penTab);
        if (hi > w) hi = w;
        if (d.w - bx0 < hi) hi = d.w - bx0;
        if (b->src.h - sy < y1) y1 = b->src.h - sy;
        if (d.h - by0 < y1) y1 = d.h - by0;
        if (hi <= lo)
            return;
        /* a board that takes the mask plane itself (ZZ9000 OP_P2D_MASK):
         * the whole image in one call, no runs, no bands */
        if (hwp && y1 > y0) {
            struct PrismPlanar source = { b->src.bm, b->src.rgbTab ? b->src.rgbTab : d.rgbTab, d.penTab };
            if (pbm_hw_planar_mask(&source, p, sx + lo, sy + y0, bx0 + lo, by0 + y0, hi - lo, y1 - y0,
                                   d.bpp <= 1 ? b->mask & planes : b->mask, b->amask, mbpr) == PR_DONE)
                return;
        }
        WORD *cur = maskRuns, *nxt = maskRuns2, nnxt = -1;   /* nnxt: the next row's runs are in nxt */
        for (y = y0; y < y1; ) {
            WORD nr, first, span, band = 1;
            if (nnxt >= 0) {
                WORD *t = cur; cur = nxt; nxt = t;
                nr = nnxt;
                nnxt = -1;
            } else
                nr = mask_runs(b->amask + (ULONG)(sy + y) * mbpr, sx + lo, hi - lo, cur);
            if (!nr) {
                y++;
                continue;
            }
            if (hw || hwp) {
                /* rows with the same mask bytes as this one join its band
                 * without being scanned (most of an icon); the row that
                 * ends the band is scanned once, as the next band's first */
                while (y + band < y1) {
                    WORD nl = mask_load(b->amask + (ULONG)(sy + y + band) * mbpr, sx + lo, hi - lo,
                                        maskAlt), q;
                    for (q = 0; q < nl && maskCur[q] == maskAlt[q]; q++)
                        ;
                    if (q < nl) {
                        ULONG *t = maskCur; maskCur = maskAlt; maskAlt = t;
                        nnxt = mask_scan(maskCur, sx + lo, hi - lo, nxt);
                        break;
                    }
                    band++;
                }
            }
            if (hwp) {
                struct PrismPlanar source = { b->src.bm, b->src.rgbTab ? b->src.rgbTab : d.rgbTab,
                                              d.penTab };
                for (k = 0; k < nr; k++)
                    if ((ULONG)cur[k * 2 + 1] * band < MASK_HW_PLANAR)
                        break;
                for (k = k < nr ? -1 : 0; k >= 0 && k < nr; k++)
                    if (pbm_hw_planar(&source, p, sx + lo + cur[k * 2], sy + y, bx0 + lo + cur[k * 2],
                                      by0 + y, cur[k * 2 + 1], band, 0xc0,
                                      d.bpp <= 1 ? b->mask & planes : b->mask) != PR_DONE) {
                        hwp = FALSE;         /* not this board: the CPU from here on */
                        break;
                    }
                if (k == nr) {
                    y += band;
                    continue;
                }
            }
            if (hw) {
                for (k = 0; k < nr; k++) {
                    WORD at = lo + cur[k * 2], n = cur[k * 2 + 1], r;
                    if ((ULONG)n * band * d.bpp >= MASK_HW_BYTES &&
                        pbm_copy(b->src.p, p, sx + at, sy + y, bx0 + at, by0 + y, n, band) == PR_DONE)
                        continue;
                    for (r = 0; r < band; r++)
                        CopyMem(b->src.pix + (ULONG)(sy + y + r) * b->src.bpr + (ULONG)(sx + at) * d.bpp,
                                d.pix + (ULONG)(by0 + y + r) * d.bpr + (ULONG)(bx0 + at) * d.bpp,
                                (ULONG)n * d.bpp);
                }
                y += band;
                continue;
            }
            for (; band > 0; band--, y++) {
                first = lo + cur[0];
                span = lo + cur[nr * 2 - 2] + cur[nr * 2 - 1] - first;
                if (d.bpp == 1) {
                    UBYTE *drow = d.pix + (ULONG)(by0 + y) * d.bpr + bx0;
                    surf_read(&b->src, sx + first, sy + y, span, rowA);
                    for (k = 0; k < nr; k++) {
                        WORD at = lo + cur[k * 2];
                        CopyMem(rowA + (at - first), drow + at, cur[k * 2 + 1]);
                    }
                } else if (d.bpp == 2) {
                    UWORD *drow = (UWORD *)(d.pix + (ULONG)(by0 + y) * d.bpr) + bx0;
                    surf_read16(&b->src, sx + first, sy + y, span, wA, d.penTab, d.fmt);
                    for (k = 0; k < nr; k++) {
                        WORD at = lo + cur[k * 2];
                        CopyMem(wA + (at - first), drow + at, (ULONG)cur[k * 2 + 1] * 2);
                    }
                } else {
                    /* true colour: the span's pixels made in fast RAM, then
                     * each run copied out whole - pf_put straight into the
                     * board was a bus cycle per byte (32-bit masked blits
                     * half the speed of 16-bit on the ZZ9000, 2026-12-04).
                     * rowW is rgbRow: made in place, never ahead of the read */
                    UBYTE *drow = d.pix + (ULONG)(by0 + y) * d.bpr + (ULONG)bx0 * d.bpp, *wp = rowW;
                    const ULONG *c = rgbRow;
                    WORD n;
                    surf_rgb(&b->src, sx + first, sy + y, span, rgbRow,
                             b->src.rgbTab ? b->src.rgbTab : d.rgbTab);
                    for (n = span; n; n--, wp += d.bpp)
                        pf_put(d.fmt, *c++, wp);
                    for (k = 0; k < nr; k++) {
                        WORD at = lo + cur[k * 2];
                        CopyMem(rowW + (ULONG)(at - first) * d.bpp, drow + (ULONG)at * d.bpp,
                                (ULONG)cur[k * 2 + 1] * d.bpp);
                    }
                }
            }
        }
        return;
    }
    /* everything else: what the minterm picks for the pixels in the mask (its
     * two high bits) and for those around it (the next two; the rest don't
     * count), as graphics.library does it: 0 the source inverted, 1 the
     * screen inverted, 2 the screen, 3 the source (tools/maskcheck.c TABLE).
     * But 0xC0 is a copy that leaves the surroundings alone, where the ROM
     * puts the source inverted: nobody means that. */
    UBYTE in = b->mt >> 6, around = (b->mt & 0xf0) == 0xc0 ? 2 : (b->mt >> 4) & 3;
    for (y = 0; y < h; y++) {
        const UBYTE *mrow = b->amask + (ULONG)(sy + y) * mbpr;
        if (sy + y < 0 || sy + y >= b->src.h || by0 + y >= d.h)
            continue;
        for (x = 0; x < w; x++) {
            WORD xx = sx + x;
            rowC[x] = xx < 0 || xx >= b->src.w ? 2 : (mrow[xx >> 3] & (0x80 >> (xx & 7))) ? in : around;
        }
        if (!direct || d.bpp == 1) {
            surf_read(&b->src, sx, sy + y, w, rowA);
            for (x = 0; x < w; x++)
                if (!rowC[x])
                    rowA[x] ^= direct ? 0xff : planes;
        }
        if (d.bpp == 1) {
            /* only the source's planes are written, the others stay (a
             * direct colour source read as pens: all of them) */
            surf_read(&d, bx0, by0 + y, w, rowB);
            for (x = 0; x < w; x++)
                if (rowC[x] == 2)
                    rowA[x] = rowB[x];
                else if (rowC[x] == 1)
                    rowA[x] = ~rowB[x];
            surf_write(&d, bx0, by0 + y, w, rowA, b->mask & (direct ? 0xff : planes));
        } else if (d.bpp == 2) {
            UWORD *drow = (UWORD *)(d.pix + (ULONG)(by0 + y) * d.bpr) + bx0;
            if (direct)
                surf_read16(&b->src, sx, sy + y, w, wA, d.penTab, d.fmt);
            for (x = 0; x < w; x++)
                switch (rowC[x]) {
                case 0: drow[x] = direct ? (UWORD)~wA[x] : d.penTab ? d.penTab[rowA[x]] : rowA[x]; break;
                case 1: drow[x] = ~drow[x]; break;
                case 3: drow[x] = direct ? wA[x] : d.penTab ? d.penTab[rowA[x]] : rowA[x]; break;
                }
        } else {
            /* true colour: made in fast RAM (rowW is rgbRow, in place), then
             * the stretches that change copied out whole, as the copy above */
            UBYTE *dp = d.pix + (ULONG)(by0 + y) * d.bpr + (ULONG)bx0 * d.bpp, *wp = rowW;
            const ULONG *ptab = b->src.rgbTab ? b->src.rgbTab : d.rgbTab;
            if (direct)
                surf_rgb(&b->src, sx, sy + y, w, rgbRow, ptab);
            else
                for (x = 0; x < w; x++)
                    rgbRow[x] = pen_rgb(ptab, rowA[x]);
            for (x = 0; x < w; x++, wp += d.bpp)
                pf_put(d.fmt, rowC[x] == 1 ? pf_get(d.fmt, dp + (ULONG)x * d.bpp) ^ 0xffffff :
                       rowC[x] == 0 && direct ? rgbRow[x] ^ 0xffffff : rgbRow[x], wp);
            for (x = 0; x < w; ) {
                WORD x0;
                if (rowC[x] == 2) { x++; continue; }
                for (x0 = x; x < w && rowC[x] != 2; x++)
                    ;
                CopyMem(rowW + (ULONG)x0 * d.bpp, dp + (ULONG)x0 * d.bpp, (ULONG)(x - x0) * d.bpp);
            }
        }
    }
}

static void blit_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                    WORD ox, WORD oy, void *ctx)
{
    struct BlitCtx *b = ctx;
    struct Surf d;
    WORD sx = b->sx + (bx0 - ox - b->dx), sy = b->sy + (by0 - oy - b->dy);
    WORD w = bx1 - bx0 + 1, h = by1 - by0 + 1;

    surf_from(p->bm, p, &d);
    /* the lock is held now: the source may have moved (VRAM paging)
     * since blit_rp looked, and if it is the shown bitmap the software
     * pointer must not be copied along */
    if (b->srcbm && b->src.p && b->src.pix != b->src.p->pix)
        surf_of(b->srcbm, &b->src);
    SW_CLEAR(b->src.p, sx, sy, sx + w - 1, sy + h - 1);
    if (!b->amask) {
        blit(&b->src, sx, sy, &d, bx0, by0, w, h, b->mt, b->mask);
        return;
    }
    blit_masked(b, p, &d, sx, sy, bx0, by0, w, h);
}

static LONG blit_rp(struct Regs *r, const UBYTE *amask)
{
    struct RastPort *rp = (struct RastPort *)r->a[1];
    struct BlitCtx b;
    WORD w = RW(4), h = RW(5);

    if (!rp_is_prism(rp) || !r->a[0])
        return 0;
    if (w <= 0 || h <= 0)
        return 1;
    surf_of((struct BitMap *)r->a[0], &b.src);
    if (dbgOn) dbg("blit_rp: src %s bpp %lu depth %lu %ldx%ld -> rp, mt %02lx mask %lx rpmask %02lx\n",
        b.src.pix ? "chunky" : "planar", (ULONG)b.src.bpp,
        (ULONG)((struct BitMap *)r->a[0])->Depth, (LONG)w, (LONG)h, (ULONG)(UBYTE)r->d[6],
        (ULONG)amask, (ULONG)rp->Mask);
    b.sx = RW(0); b.sy = RW(1);
    b.dx = RW(2); b.dy = RW(3);
    if (amask && dbgOn)
        dbg("  masked: src bitmap %ldx%ld BytesPerRow %lu, from %ld,%ld to %ld,%ld\n",
            (LONG)b.src.w, (LONG)b.src.h, (ULONG)((struct BitMap *)r->a[0])->BytesPerRow,
            (LONG)b.sx, (LONG)b.sy, (LONG)b.dx, (LONG)b.dy);
#ifdef PRISM_TRACE
    if (amask) {
        struct BitMap *sb = (struct BitMap *)r->a[0];
        const UBYTE *m = amask + 8 * sb->BytesPerRow;
        dbg("  planes %lx %lx %lx %lx %lx %lx %lx %lx flags %02x dm %u fg %u bg %u\n",
            (ULONG)sb->Planes[0], (ULONG)sb->Planes[1], (ULONG)sb->Planes[2], (ULONG)sb->Planes[3],
            (ULONG)sb->Planes[4], (ULONG)sb->Planes[5], (ULONG)sb->Planes[6], (ULONG)sb->Planes[7],
            sb->Flags, rp->DrawMode, rp->FgPen, rp->BgPen);
        dbg("  mask row 8: %02x %02x %02x %02x %02x %02x %02x %02x\n", m[0], m[1], m[2], m[3], m[4],
            m[5], m[6], m[7]);
        if (!b.src.pix && sb->Planes[0] && sb->Planes[0] != (PLANEPTR)-1) {
            const UBYTE *q = sb->Planes[0] + 8 * sb->BytesPerRow;
            dbg("  plane 0 row 8: %02x %02x %02x %02x %02x %02x %02x %02x\n", q[0], q[1], q[2], q[3],
                q[4], q[5], q[6], q[7]);
        }
    }
#endif
    if (!b.src.pix || amask)
        blit_settle();                       /* planar source or mask: let the blitter finish */
    b.mt = (UBYTE)r->d[6];
    b.mask = rp->Mask;
    b.amask = amask;
    b.srcbm = (struct BitMap *)r->a[0];
    clip_rp_q(rp, b.dx, b.dy, b.dx + w - 1, b.dy + h - 1, blit_cb, &b,
              b.src.pix && !amask && (LONG)w * h <= QUICK_AREA);
    return 1;
}

/* BltBitMapRastPort(src a0, xSrc d0, ySrc d1, rp a1, xDest d2, yDest d3,
 *                   xSize d4, ySize d5, minterm d6) */
LONG h_BltBitMapRastPort(struct Regs *r)
{
    TRACE("BltBitMapRastPort");
    FOREIGN(h_BltBitMapRastPort, 1);
    return blit_rp(r, NULL);
}

/* BltMaskBitMapRastPort(src a0, xSrc d0, ySrc d1, rp a1, xDest d2,
 *                       yDest d3, xSize d4, ySize d5, minterm d6, mask a2) */
LONG h_BltMaskBitMapRastPort(struct Regs *r)
{
    TRACE("BltMaskBitMapRastPort");
    FOREIGN(h_BltMaskBitMapRastPort, 1);
    return blit_rp(r, (const UBYTE *)r->a[2]);
}

/* Copy out of a RastPort's visible/backed-up pieces into a surface. */
struct GrabCtx { struct Surf *dst; WORD x0, y0; };

static void grab_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                    WORD ox, WORD oy, void *ctx)
{
    struct GrabCtx *g = ctx;
    struct Surf s;
    surf_from(p->bm, p, &s);
    blit(&s, bx0, by0, g->dst, bx0 - ox - g->x0, by0 - oy - g->y0,
         bx1 - bx0 + 1, by1 - by0 + 1, 0xc0, 0xff);
}

/* Does an rp rectangle lie wholly in one visible ClipRect of L (or is
 * there no layer)? Then it is plain bitmap at rp + (ox, oy). Layer locked. */
static BOOL in_one_piece(struct Layer *L, WORD x0, WORD y0, WORD x1, WORD y1, WORD *ox, WORD *oy)
{
    struct ClipRect *cr;
    WORD lx, ly;

    if (!L) {
        *ox = *oy = 0;
        return TRUE;
    }
    lx = L->bounds.MinX - L->Scroll_X;
    ly = L->bounds.MinY - L->Scroll_Y;
    x0 += lx; x1 += lx; y0 += ly; y1 += ly;
    for (cr = L->ClipRect; cr; cr = cr->Next)
        if (x0 >= cr->bounds.MinX && x1 <= cr->bounds.MaxX &&
            y0 >= cr->bounds.MinY && y1 <= cr->bounds.MaxY) {
            if (cr->obscured)
                return FALSE;
            *ox = lx;
            *oy = ly;
            return TRUE;
        }
    return FALSE;
}

/* A simple-refresh layer keeps no pixels for its hidden parts, and the ROM's
 * ClipBlit leaves the places they would land on as they are (no damage
 * list, unlike ScrollRaster: tools/clipdamage). The parts of the source
 * rectangle that have pixels, as a region relative to the rectangle's
 * corner, or NULL when all of it has (or the layer keeps its pixels, or
 * there is no memory: everything is copied then, as before). */
static __attribute__((noinline)) struct Region *clip_seen(struct Layer *L, WORD x0, WORD y0, WORD w, WORD h)
{
    struct Region *rg;
    struct RegionRectangle *rr;
    struct ClipRect *cr;
    struct Rectangle rc;
    LONG area = 0;
    BOOL ok = TRUE;

    if (!L || !(L->Flags & LAYERSIMPLE) || !(rg = NewRegion()))
        return NULL;
    LockLayerRom(L);
    x0 += L->bounds.MinX - L->Scroll_X;
    y0 += L->bounds.MinY - L->Scroll_Y;
    for (cr = L->ClipRect; ok && cr; cr = cr->Next) {
        if (cr->obscured && !cr->BitMap)
            continue;
        rc.MinX = cr->bounds.MinX - x0; rc.MinY = cr->bounds.MinY - y0;
        rc.MaxX = cr->bounds.MaxX - x0; rc.MaxY = cr->bounds.MaxY - y0;
        if (rc.MinX < 0) rc.MinX = 0;
        if (rc.MinY < 0) rc.MinY = 0;
        if (rc.MaxX > w - 1) rc.MaxX = w - 1;
        if (rc.MaxY > h - 1) rc.MaxY = h - 1;
        if (rc.MinX <= rc.MaxX && rc.MinY <= rc.MaxY)
            ok = OrRectRegion(rg, &rc);
    }
    UnlockLayerRom(L);
    for (rr = rg->RegionRectangle; rr; rr = rr->Next)
        area += (LONG)(rr->bounds.MaxX - rr->bounds.MinX + 1) * (rr->bounds.MaxY - rr->bounds.MinY + 1);
    if (!ok || area == (LONG)w * h) {
        DisposeRegion(rg);
        return NULL;
    }
    return rg;
}

/* the buffer out to a planar bitmap without a layer (lock held): all of
 * it, or only the pieces in seen */
static __attribute__((noinline)) void clip_put(struct Region *seen, struct Surf *tmp, struct Surf *d,
                                               WORD dx, WORD dy, WORD w, WORD h, UBYTE mt, UBYTE mask)
{
    struct RegionRectangle *rr;

    if (!seen) {
        blit(tmp, 0, 0, d, dx, dy, w, h, mt, mask);
        return;
    }
    for (rr = seen->RegionRectangle; rr; rr = rr->Next) {
        WORD x0 = seen->bounds.MinX + rr->bounds.MinX, y0 = seen->bounds.MinY + rr->bounds.MinY;
        blit(tmp, x0, y0, d, dx + x0, dy + y0, rr->bounds.MaxX - rr->bounds.MinX + 1,
             rr->bounds.MaxY - rr->bounds.MinY + 1, mt, mask);
    }
}

/* ClipBlit(srcRP a0, xSrc d0, ySrc d1, dstRP a1, xDest d2, yDest d3,
 *          xSize d4, ySize d5, minterm d6): source rectangle through the
 * source's clipping into a buffer in the source's format, then out through
 * the destination's. Within one window, with both rectangles fully
 * visible (scrolling a list or a text view), it is one direct blit - the
 * card's blitter when it is VRAM. */
LONG h_ClipBlit(struct Regs *r)
{
    TRACE("ClipBlit");
    FOREIGN(h_ClipBlit, 1);
    struct RastPort *srp = (struct RastPort *)r->a[0], *drp = (struct RastPort *)r->a[1];
    WORD sx = RW(0), sy = RW(1), dx = RW(2), dy = RW(3), w = RW(4), h = RW(5);
    struct PBitMap *sp, *dp;
    struct Region *seen;
    struct Surf tmp;
    struct GrabCtx g;
    struct BlitCtx b;

    /* each side looked up once (rp_pbm), and handed on */
    sp = rp_pbm(srp);
    dp = rp_pbm(drp);
    if (!sp || !dp) {
        /* Ours on one side, a plain planar RastPort without a layer on the
         * other (an off-screen buffer - a program saving what is under
         * something): ROM ClipBlit cannot read or write our side (it saw the
         * dummy plane - pen 0 - and wrote into it), so it is done here, as
         * BltBitMap is. A planar side with a layer stays with the ROM. */
        struct RastPort *prp = sp ? drp : srp;
        if ((!sp && !dp) || prp->Layer || !prp->BitMap || (prp->BitMap->Flags & BMF_PRISM))
            return 0;
        if (w <= 0 || h <= 0)
            return 1;
        if (sp) {
            struct Surf d;
            memset(&tmp, 0, sizeof(tmp));
            tmp.bpp = sp->bpp; tmp.penTab = sp->penTab; tmp.rgbTab = sp->rgbTab; tmp.fmt = sp->fmt;
            tmp.bpr = (ULONG)w * tmp.bpp; tmp.w = w; tmp.h = h;
            if (!(tmp.pix = AllocVec(tmp.bpr * h, MEMF_ANY | MEMF_CLEAR)))
                return 1;
            seen = clip_seen(srp->Layer, sx, sy, w, h);
            g.dst = &tmp; g.x0 = sx; g.y0 = sy;
            clip_rp(srp, sx, sy, sx + w - 1, sy + h - 1, grab_cb, &g);
            blit_settle();                       /* the planar side: the blitter's */
            ObtainSemaphore(&lock);
            pixelGen++;
            surf_of(drp->BitMap, &d);
            clip_put(seen, &tmp, &d, dx, dy, w, h, (UBYTE)r->d[6], drp->Mask);
            UNLOCK();
            if (seen) DisposeRegion(seen);
            FreeVec(tmp.pix);
        } else {
            surf_of(srp->BitMap, &b.src);
            b.srcbm = srp->BitMap;
            b.sx = sx; b.sy = sy; b.dx = dx; b.dy = dy;
            b.mt = (UBYTE)r->d[6]; b.mask = drp->Mask; b.amask = NULL;
            blit_settle();
            clip_rp(drp, dx, dy, dx + w - 1, dy + h - 1, blit_cb, &b);
        }
        return 1;
    }
    if (w <= 0 || h <= 0)
        return 1;
    if (srp->Layer == drp->Layer && sp == dp) {
        struct Layer *L = srp->Layer;
        WORD ox, oy, ox2, oy2;
        BOOL direct;
        if (L) LockLayerRom(L);
        direct = in_one_piece(L, sx, sy, sx + w - 1, sy + h - 1, &ox, &oy) &&
                 in_one_piece(L, dx, dy, dx + w - 1, dy + h - 1, &ox2, &oy2);
        if (direct) {
            struct Surf s;
            ObtainSemaphore(&lock);
            prismActivity++;
            pixelGen++;
            surf_from(srp->BitMap, sp, &s);  /* under the lock (VRAM paging) */
            SW_CLEAR(s.p, sx + ox, sy + oy, sx + ox + w - 1, sy + oy + h - 1);
            SW_CLEAR(s.p, dx + ox, dy + oy, dx + ox + w - 1, dy + oy + h - 1);
            if (s.p) s.p->modified = prismActivity;
            blit(&s, sx + ox, sy + oy, &s, dx + ox, dy + oy, w, h, (UBYTE)r->d[6], drp->Mask);
            UNLOCK();
        }
        if (L) UnlockLayerRom(L);
        if (direct)
            return 1;
    }
    memset(&tmp, 0, sizeof(tmp));
    tmp.bpp = sp->bpp;
    tmp.penTab = sp->penTab;
    tmp.rgbTab = sp->rgbTab;
    tmp.fmt = sp->fmt;
    tmp.bpr = (ULONG)w * tmp.bpp;
    tmp.w = w;
    tmp.h = h;
    if (!(tmp.pix = AllocVec(tmp.bpr * h, MEMF_ANY | MEMF_CLEAR)))
        return 1;
    seen = clip_seen(srp->Layer, sx, sy, w, h);
    g.dst = &tmp; g.x0 = sx; g.y0 = sy;
    clip_rp(srp, sx, sy, sx + w - 1, sy + h - 1, grab_cb, &g);
    b.src = tmp;
    b.mt = (UBYTE)r->d[6]; b.mask = drp->Mask; b.amask = NULL; b.srcbm = NULL;
    if (!seen) {
        b.sx = 0; b.sy = 0; b.dx = dx; b.dy = dy;
        clip_rp(drp, dx, dy, dx + w - 1, dy + h - 1, blit_cb, &b);
    } else {
        /* only the pieces that had pixels (here, not in a function of its
         * own: this chain is the deepest one in tests/stack_audit.sh) */
        struct RegionRectangle *rr;
        for (rr = seen->RegionRectangle; rr; rr = rr->Next) {
            b.sx = seen->bounds.MinX + rr->bounds.MinX; b.sy = seen->bounds.MinY + rr->bounds.MinY;
            b.dx = dx + b.sx; b.dy = dy + b.sy;
            clip_rp(drp, b.dx, b.dy, b.dx + rr->bounds.MaxX - rr->bounds.MinX,
                    b.dy + rr->bounds.MaxY - rr->bounds.MinY, blit_cb, &b);
        }
        DisposeRegion(seen);
    }
    FreeVec(tmp.pix);
    return 1;
}

/* ---- scrolling ------------------------------------------------------ */

/* nofill: the strip that scrolls in is left for the layer's backfill hook */
struct ScrollCtx { WORD dx, dy; UBYTE bgpen; BOOL nofill; };

static void scroll_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                      WORD ox, WORD oy, void *ctx)
{
    struct ScrollCtx *c = ctx;
    struct Surf s;
    WORD w = bx1 - bx0 + 1, h = by1 - by0 + 1;
    WORD adx = c->dx < 0 ? -c->dx : c->dx, ady = c->dy < 0 ? -c->dy : c->dy;

    if (adx < w && ady < h) {
        /* content moves by (-dx, -dy) inside the piece */
        WORD sx = bx0 + (c->dx > 0 ? c->dx : 0), sy = by0 + (c->dy > 0 ? c->dy : 0);
        WORD tx = bx0 + (c->dx < 0 ? -c->dx : 0), ty = by0 + (c->dy < 0 ? -c->dy : 0);
        /* the piece is already inside the bitmap: straight to the board's
         * copy when it can, without blit's clipping and frame (ScrollRaster
         * was 5% behind 1.0.2 on the 68030 through blit) */
        if ((LONG)(w - adx) * (h - ady) <= 256 ||
            !blit_vram(p, sx, sy, tx, ty, w - adx, h - ady)) {
            surf_from(p->bm, p, &s);
            blit(&s, sx, sy, &s, tx, ty, w - adx, h - ady, 0xc0, 0xff);
        }
    }
    if (c->nofill)
        return;
    /* clear what scrolled in */
    if (c->dy > 0) fill(p, bx0, by1 - (ady < h ? ady : h) + 1, bx1, by1, c->bgpen, 0xff, FALSE);
    if (c->dy < 0) fill(p, bx0, by0, bx1, by0 + (ady < h ? ady : h) - 1, c->bgpen, 0xff, FALSE);
    if (c->dx > 0) fill(p, bx1 - (adx < w ? adx : w) + 1, by0, bx1, by1, c->bgpen, 0xff, FALSE);
    if (c->dx < 0) fill(p, bx0, by0, bx0 + (adx < w ? adx : w) - 1, by1, c->bgpen, 0xff, FALSE);
}

static void bgfill_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                      WORD ox, WORD oy, void *ctx)
{
    fill(p, bx0, by0, bx1, by1, ((struct ScrollCtx *)ctx)->bgpen, 0xff, FALSE);
}

/* A simple-refresh layer keeps no pixels for its hidden parts (they have
 * no ClipRect at all, or one without a bitmap), so what a scroll brings
 * out from under another window cannot be drawn. As the ROM does, those
 * places go on the layer's damage list (with LAYERREFRESH) for the program
 * to redraw: where the hidden parts of the rectangle land, less what is
 * hidden there too (issue #44: a console that scrolled under a window on
 * top of it kept holes). The region to add, in the damage list's
 * coordinates (the layer's), or NULL for none. Layer locked. */
static struct Region *scroll_damage(struct Layer *L, WORD x0, WORD y0, WORD x1, WORD y1,
                                    WORD dx, WORD dy)
{
    WORD lx = L->bounds.MinX - L->Scroll_X, ly = L->bounds.MinY - L->Scroll_Y;
    WORD bx = L->bounds.MinX, by = L->bounds.MinY;
    struct Region *hid, *rg = NULL;
    struct RegionRectangle *rr;
    struct ClipRect *cr;
    struct Rectangle rc;
    BOOL ok = TRUE;

    if (!(L->Flags & LAYERSIMPLE) || !(hid = NewRegion()))
        return NULL;
    /* the rectangle on the screen, less every part that has pixels */
    x0 += lx; x1 += lx; y0 += ly; y1 += ly;
    rc.MinX = x0; rc.MinY = y0; rc.MaxX = x1; rc.MaxY = y1;
    ok = OrRectRegion(hid, &rc);
    for (cr = L->ClipRect; ok && cr; cr = cr->Next)
        if (!cr->obscured || cr->BitMap)
            ok = ClearRectRegion(hid, &cr->bounds);
    if (ok && hid->RegionRectangle && (rg = NewRegion())) {
        /* where each hidden piece lands, inside the rectangle */
        for (rr = hid->RegionRectangle; ok && rr; rr = rr->Next) {
            WORD sx0 = hid->bounds.MinX + rr->bounds.MinX - dx, sy0 = hid->bounds.MinY + rr->bounds.MinY - dy;
            WORD sx1 = hid->bounds.MinX + rr->bounds.MaxX - dx, sy1 = hid->bounds.MinY + rr->bounds.MaxY - dy;

            if (sx0 < x0) sx0 = x0;
            if (sy0 < y0) sy0 = y0;
            if (sx1 > x1) sx1 = x1;
            if (sy1 > y1) sy1 = y1;
            if (sx0 > sx1 || sy0 > sy1)
                continue;
            rc.MinX = sx0; rc.MinY = sy0; rc.MaxX = sx1; rc.MaxY = sy1;
            ok = OrRectRegion(rg, &rc);
        }
        /* less what is hidden there */
        for (rr = hid->RegionRectangle; ok && rr; rr = rr->Next) {
            rc.MinX = hid->bounds.MinX + rr->bounds.MinX; rc.MinY = hid->bounds.MinY + rr->bounds.MinY;
            rc.MaxX = hid->bounds.MinX + rr->bounds.MaxX; rc.MaxY = hid->bounds.MinY + rr->bounds.MaxY;
            ok = ClearRectRegion(rg, &rc);
        }
        if (!ok || !rg->RegionRectangle) {
            DisposeRegion(rg);
            rg = NULL;
        } else {
            /* from the screen's coordinates to the layer's */
            rg->bounds.MinX -= bx; rg->bounds.MaxX -= bx;
            rg->bounds.MinY -= by; rg->bounds.MaxY -= by;
        }
    }
    DisposeRegion(hid);
    return rg;
}

/* A rectangle split over several ClipRects (a window partly covered):
 * content has to move from one piece into another, and out of or into
 * backing store. The whole rectangle is read through the clipping into a
 * buffer, written back shifted, and the strip that scrolled in cleared.
 * What a simple-refresh window had hidden becomes damage (scroll_damage). */
static BOOL scroll_pieces(struct RastPort *rp, WORD x0, WORD y0, WORD x1, WORD y1,
                          struct ScrollCtx *c)
{
    WORD w = x1 - x0 + 1, h = y1 - y0 + 1;
    WORD adx = c->dx < 0 ? -c->dx : c->dx, ady = c->dy < 0 ? -c->dy : c->dy;
    struct PBitMap *p = pbm_get(rp->BitMap);
    struct Region *dmg = NULL;
    struct Surf tmp;
    struct GrabCtx g;
    struct BlitCtx b;

    if (adx < w && ady < h) {
        memset(&tmp, 0, sizeof(tmp));
        tmp.bpp = p->bpp;
        tmp.penTab = p->penTab;
        tmp.rgbTab = p->rgbTab;
        tmp.fmt = p->fmt;
        tmp.bpr = (ULONG)w * tmp.bpp;
        tmp.w = w;
        tmp.h = h;
        if (!(tmp.pix = AllocVec(tmp.bpr * h, MEMF_ANY | MEMF_CLEAR)))
            return FALSE;
        b.sx = c->dx > 0 ? c->dx : 0;
        b.sy = c->dy > 0 ? c->dy : 0;
        b.dx = x0 + (c->dx < 0 ? adx : 0);
        b.dy = y0 + (c->dy < 0 ? ady : 0);
        if (rp->Layer && (dmg = scroll_damage(rp->Layer, x0, y0, x1, y1, c->dx, c->dy))) {
            /* the damage keeps the pixels it has, as with the ROM: the
             * buffer starts as what is at each pixel's destination */
            g.dst = &tmp; g.x0 = x0 - c->dx; g.y0 = y0 - c->dy;
            clip_rp(rp, b.dx, b.dy, b.dx + w - adx - 1, b.dy + h - ady - 1, grab_cb, &g);
        }
        g.dst = &tmp; g.x0 = x0; g.y0 = y0;
        clip_rp(rp, x0, y0, x1, y1, grab_cb, &g);
        b.src = tmp;
        b.mt = 0xc0; b.mask = 0xff; b.amask = NULL; b.srcbm = NULL;
        clip_rp(rp, b.dx, b.dy, b.dx + w - adx - 1, b.dy + h - ady - 1, blit_cb, &b);
        FreeVec(tmp.pix);
        if (dmg) {
            if (rp->Layer->DamageList && OrRegionRegion(dmg, rp->Layer->DamageList))
                rp->Layer->Flags |= LAYERREFRESH;
            DisposeRegion(dmg);
        }
    }
    if (c->nofill)
        return TRUE;
    if (ady > h) ady = h;
    if (adx > w) adx = w;
    if (c->dy > 0) clip_rp(rp, x0, y1 - ady + 1, x1, y1, bgfill_cb, c);
    if (c->dy < 0) clip_rp(rp, x0, y0, x1, y0 + ady - 1, bgfill_cb, c);
    if (c->dx > 0) clip_rp(rp, x1 - adx + 1, y0, x1, y1, bgfill_cb, c);
    if (c->dx < 0) clip_rp(rp, x0, y0, x0 + adx - 1, y1, bgfill_cb, c);
    return TRUE;
}

/* ScrollRasterBF in a layer with a backfill hook of its own: the strips
 * that scrolled in go through EraseRect, which calls the hook (Directory
 * Opus 5 paints its listers' background with one, issue #46). As the ROM
 * does it: each strip whole, so the corner of a diagonal scroll twice, and
 * the rectangle once when nothing of it was left (tools/scrollbf). */
static __attribute__((noinline)) void scroll_erase(struct RastPort *rp, struct Layer *L, WORD dx, WORD dy,
                                                   WORD x0, WORD y0, WORD x1, WORD y1)
{
    WORD adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;

    if (x0 < L->Scroll_X) x0 = L->Scroll_X;
    if (y0 < L->Scroll_Y) y0 = L->Scroll_Y;
    if (x1 > L->Scroll_X + L->bounds.MaxX - L->bounds.MinX)
        x1 = L->Scroll_X + L->bounds.MaxX - L->bounds.MinX;
    if (y1 > L->Scroll_Y + L->bounds.MaxY - L->bounds.MinY)
        y1 = L->Scroll_Y + L->bounds.MaxY - L->bounds.MinY;
    if (x0 > x1 || y0 > y1)
        return;
    if (adx > x1 - x0 || ady > y1 - y0) {
        EraseRect(rp, x0, y0, x1, y1);
        return;
    }
    if (dy > 0) EraseRect(rp, x0, y1 - ady + 1, x1, y1);
    if (dy < 0) EraseRect(rp, x0, y0, x1, y0 + ady - 1);
    if (dx > 0) EraseRect(rp, x1 - adx + 1, y0, x1, y1);
    if (dx < 0) EraseRect(rp, x0, y0, x0 + adx - 1, y1);
}

static LONG do_scroll(struct Regs *r, BOOL bf)
{
    struct RastPort *rp = (struct RastPort *)r->a[1];
    struct Layer *L = rp->Layer;
    struct ScrollCtx c;
    WORD x0 = RW(2), y0 = RW(3), x1 = RW(4), y1 = RW(5), ox, oy;

    if (!rp_is_prism(rp))
        return 0;
    c.dx = RW(0);
    c.dy = RW(1);
    c.bgpen = bf ? 0 : rp->BgPen;
    /* ScrollRasterBF clears as EraseRect does: pen 0, or the layer's own
     * backfill hook (none at all with LAYERS_NOBACKFILL) */
    c.nofill = bf && L && L->BackFill != LAYERS_BACKFILL;
    /* Without a layer the ROM leaves the rectangle alone when the distance
     * is its whole width or height, or more; with one it clears it (KS
     * 3.2.3 on a native screen, and p96cts ScrollRaster-amounts, #37). */
    if (!L && x0 <= x1 && y0 <= y1) {
        LONG adx = c.dx < 0 ? -(LONG)c.dx : c.dx, ady = c.dy < 0 ? -(LONG)c.dy : c.dy;
        if (adx > x1 - x0 || ady > y1 - y0)
            return 1;
    }
    /* (a layer that is one unobscured ClipRect is always one piece) */
    if (L && !L->SuperBitMap && x0 <= x1 && y0 <= y1 && (c.dx || c.dy) &&
        !(L->ClipRect && !L->ClipRect->Next && !L->ClipRect->obscured)) {
        BOOL one;
        LockLayerRom(L);
        /* the part inside the layer: outside it there is nothing to move */
        if (x0 < L->Scroll_X) x0 = L->Scroll_X;
        if (y0 < L->Scroll_Y) y0 = L->Scroll_Y;
        if (x1 > L->Scroll_X + L->bounds.MaxX - L->bounds.MinX)
            x1 = L->Scroll_X + L->bounds.MaxX - L->bounds.MinX;
        if (y1 > L->Scroll_Y + L->bounds.MaxY - L->bounds.MinY)
            y1 = L->Scroll_Y + L->bounds.MaxY - L->bounds.MinY;
        if (x0 > x1 || y0 > y1) {
            UnlockLayerRom(L);
            return 1;
        }
        one = in_one_piece(L, x0, y0, x1, y1, &ox, &oy);
        /* the layer stays locked: clip_rp locks it again (nests) */
        if (!one && scroll_pieces(rp, x0, y0, x1, y1, &c)) {
            UnlockLayerRom(L);
            goto strips;
        }
        UnlockLayerRom(L);
    }
    clip_rp(rp, x0, y0, x1, y1, scroll_cb, &c);
strips:
    if (c.nofill && L->BackFill != LAYERS_NOBACKFILL)
        scroll_erase(rp, L, c.dx, c.dy, RW(2), RW(3), RW(4), RW(5));
    return 1;
}

/* ScrollRaster(rp a1, dx d0, dy d1, xMin d2, yMin d3, xMax d4, yMax d5) */
LONG h_ScrollRaster(struct Regs *r)
{
    FOREIGN(h_ScrollRaster, 1);
    return do_scroll(r, FALSE);
}

LONG h_ScrollRasterBF(struct Regs *r)
{
    FOREIGN(h_ScrollRasterBF, 1);
    return do_scroll(r, TRUE);
}

/* ---- chunky pen arrays ---------------------------------------------- */

struct ArrCtx { UBYTE *buf; LONG bpr; WORD x0, y0; LONG count; UBYTE mask; };

static void read_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                    WORD ox, WORD oy, void *ctx)
{
    struct ArrCtx *c = ctx;
    struct Surf s;
    WORD y, w = bx1 - bx0 + 1;
    surf_from(p->bm, p, &s);
    for (y = by0; y <= by1; y++) {
        surf_read(&s, bx0, y, w, c->buf + (LONG)(y - oy - c->y0) * c->bpr + (bx0 - ox - c->x0));
        c->count += w;
    }
}

static void write_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                     WORD ox, WORD oy, void *ctx)
{
    struct ArrCtx *c = ctx;
    struct Surf s;
    WORD y, w = bx1 - bx0 + 1;
    if (p->bpp == 1 && p->pix && c->mask == 0xff) {
        /* pens as they are: a row at a time straight into the bitmap, no
         * call per row (WritePixelArray8 and WriteChunkyPixels of 100x100,
         * P96Speed's case) */
        UBYTE *d = p->pix + (ULONG)by0 * p->bpr + bx0;
        const UBYTE *a = c->buf + (LONG)(by0 - oy - c->y0) * c->bpr + (bx0 - ox - c->x0);
        ULONG dbpr = p->bpr, abpr = c->bpr;
        for (y = by0; y <= by1; y++, d += dbpr, a += abpr)
            copy_row(a, d, (ULONG)w);
        c->count += (LONG)w * (by1 - by0 + 1);
        return;
    }
    surf_from(p->bm, p, &s);
    for (y = by0; y <= by1; y++) {
        surf_write(&s, bx0, y, w, c->buf + (LONG)(y - oy - c->y0) * c->bpr + (bx0 - ox - c->x0),
                   c->mask);
        c->count += w;
    }
}

static LONG rw_array(struct RastPort *rp, WORD x0, WORD y0, WORD x1, WORD y1,
                     UBYTE *array, LONG bpr, BOOL write)
{
    struct ArrCtx c;
    c.buf = array; c.bpr = bpr; c.x0 = x0; c.y0 = y0; c.count = 0;
    /* the write mask counts, as in the ROM (it blits through the RastPort);
     * the draw mode does not */
    c.mask = rp->Mask;
    clip_rp(rp, x0, y0, x1, y1, write ? write_cb : read_cb, &c);
    return c.count;
}

/* WriteChunkyPixels(rp a0, xstart d0, ystart d1, xstop d2, ystop d3,
 *                   array a2, bytesperrow d4) */
LONG h_WriteChunkyPixels(struct Regs *r)
{
    TRACE("WriteChunkyPixels");
    FOREIGN(h_WriteChunkyPixels, 0);
    struct RastPort *rp = (struct RastPort *)r->a[0];
    if (!rp_is_prism(rp))
        return 0;
    rw_array(rp, (UWORD)r->d[0], (UWORD)r->d[1], (UWORD)r->d[2], (UWORD)r->d[3],
             (UBYTE *)r->a[2], r->d[4], TRUE);
    return 1;
}

/* Write/ReadPixelArray8(rp a0, xstart d0, ystart d1, xstop d2, ystop d3,
 *                       array a2, temprp a1) -> pixel count */
LONG h_WritePixelArray8(struct Regs *r)
{
    TRACE("WritePixelArray8");
    FOREIGN(h_WritePixelArray8, 0);
    struct RastPort *rp = (struct RastPort *)r->a[0];
    WORD x0 = (UWORD)r->d[0], x1 = (UWORD)r->d[2];
    if (!rp_is_prism(rp))
        return 0;
    r->d[0] = rw_array(rp, x0, (UWORD)r->d[1], x1, (UWORD)r->d[3], (UBYTE *)r->a[2],
                       ((x1 - x0 + 1 + 15) >> 4) << 4, TRUE);
    return 1;
}

LONG h_ReadPixelArray8(struct Regs *r)
{
    TRACE("ReadPixelArray8");
    FOREIGN(h_ReadPixelArray8, 0);
    struct RastPort *rp = (struct RastPort *)r->a[0];
    WORD x0 = (UWORD)r->d[0], x1 = (UWORD)r->d[2];
    if (!rp_is_prism(rp))
        return 0;
    r->d[0] = rw_array(rp, x0, (UWORD)r->d[1], x1, (UWORD)r->d[3], (UBYTE *)r->a[2],
                       ((x1 - x0 + 1 + 15) >> 4) << 4, FALSE);
    return 1;
}

/* Write/ReadPixelLine8(rp a0, xstart d0, ystart d1, width d2, array a2,
 *                      temprp a1) -> pixel count */
LONG h_WritePixelLine8(struct Regs *r)
{
    TRACE("WritePixelLine8");
    FOREIGN(h_WritePixelLine8, 0);
    struct RastPort *rp = (struct RastPort *)r->a[0];
    WORD x0 = (UWORD)r->d[0], y = (UWORD)r->d[1], w = (UWORD)r->d[2];
    if (!rp_is_prism(rp))
        return 0;
    r->d[0] = rw_array(rp, x0, y, x0 + w - 1, y, (UBYTE *)r->a[2], w, TRUE);
    return 1;
}

LONG h_ReadPixelLine8(struct Regs *r)
{
    TRACE("ReadPixelLine8");
    FOREIGN(h_ReadPixelLine8, 0);
    struct RastPort *rp = (struct RastPort *)r->a[0];
    WORD x0 = (UWORD)r->d[0], y = (UWORD)r->d[1], w = (UWORD)r->d[2];
    if (!rp_is_prism(rp))
        return 0;
    r->d[0] = rw_array(rp, x0, y, x0 + w - 1, y, (UBYTE *)r->a[2], w, FALSE);
    return 1;
}
