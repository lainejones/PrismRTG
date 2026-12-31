/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * cgx.c - cybergraphics.library for programs written for CyberGraphX /
 * Picasso96 (IBrowse, AWeb, Amelinium, datatypes...).
 *
 * PrismD builds the library in memory and adds it to exec's list, so
 * OpenLibrary("cybergraphics.library") finds it without a disk file. The
 * functions work on Prism bitmaps: direct access (LockBitMap,
 * GetCyberMapAttr), pixel arrays in RGB/ARGB/LUT8/grey through a
 * RastPort's clipping, and mode queries over Prism's mode table.
 *
 * Every call is counted and the first few of each are logged, so a run of
 * a browser shows what it really uses.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/libraries.h>
#include <exec/execbase.h>
#include <exec/semaphores.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <graphics/clip.h>
#include <graphics/layers.h>
#include <utility/tagitem.h>
#include <utility/hooks.h>
#include <cybergraphx/cybergraphics.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/utility.h>
#include <libraries/asl.h>
#include <proto/asl.h>
#include <string.h>
#include "prism.h"
#include "prismint.h"
#include "row16.h"
#include "copyrow.h"
#include "div.h"

extern struct ExecBase *SysBase;
extern struct Library *UtilityBase;

static struct Library *cgxBase;
static char libName[] = "cybergraphics.library";
static char libId[] = "cybergraphics.library 43.0 (13.10.2026) Prism";

/* A public semaphore with the library's name, there as long as the library
 * is: some programs look for it instead of opening the library (SGrab 1.22,
 * which else refuses every screen deeper than 8 bits). */
static struct SignalSemaphore cgxSem;
static BOOL cgxSemAdded;

/* ---- call log --------------------------------------------------------- */

enum { F_IsCyberModeID, F_BestCModeID, F_CModeRequest, F_AllocCModeList, F_FreeCModeList,
       F_ScalePixelArray, F_GetCyberMapAttr, F_GetCyberIDAttr, F_ReadRGBPixel,
       F_WriteRGBPixel, F_ReadPixelArray, F_WritePixelArray, F_MovePixelArray,
       F_InvertPixelArray, F_FillPixelArray, F_DoCDrawMethod, F_CVideoCtrl,
       F_LockBitMap, F_UnLockBitMap, F_UnLockBitMapTags, F_ExtractColor,
       F_WriteLUTPixelArray, F_WritePixelArrayAlpha, F_BltTemplateAlpha, F_ProcessPixelArray,
       F_Private, F_COUNT };
static UWORD calls[F_COUNT];

#ifdef PRISM_TRACE
#define LOG(f, ...) do { memchk("cgx " #f); dbg("cgx: " __VA_ARGS__); } while (0)
#else
#define LOG(f, ...) do { if (calls[f]++ < 40) dbg("cgx: " __VA_ARGS__); } while (0)
#endif

/* ---- formats -------------------------------------------------------- */

#define pixfmt(f) pf_to_pixfmt(f)

static UBYTE bits_of(UBYTE fmt)
{
    switch (pf_bpp(fmt)) {
    case 1: return 8;
    case 3: return 24;
    case 4: return 32;
    }
    return (fmt == PF_RGB555LE || fmt == PF_RGB555BE || fmt == PF_BGR555LE) ? 15 : 16;
}

static BOOL rp_ours(struct RastPort *rp)
{
    return rp && rp->BitMap && pbm_get(rp->BitMap);
}

/* Nearest pen to an RGB colour on an 8-bit bitmap, with a 12-bit cache
 * (rebuilt per call: palettes change). Caller holds the lock. A hit is
 * inlined into the per-pixel loops; only a miss calls out. */
static UWORD penCache[4096];
static ULONG *cacheTab;

#define PEN_KEY(rgb) ((((rgb) >> 12) & 0xf00) | (((rgb) >> 8) & 0xf0) | (((rgb) >> 4) & 0xf))

static UBYTE nearest_search(struct PBitMap *p, ULONG rgb)
{
    UWORD key = PEN_KEY(rgb), i, best = 0;
    LONG bd = 0x7fffffff;
    if (!p->rgbTab)
        return 0;
    if (cacheTab != p->rgbTab) {
        memset(penCache, 0xff, sizeof(penCache));
        cacheTab = p->rgbTab;
    }
    if (penCache[key] != 0xffff)
        return penCache[key];
    for (i = 0; i < (1 << p->depth) && i < 256; i++) {
        ULONG c = p->rgbTab[i];
        LONG dr = (LONG)((c >> 16) & 255) - ((rgb >> 16) & 255);
        LONG dg = (LONG)((c >> 8) & 255) - ((rgb >> 8) & 255);
        LONG db = (LONG)(c & 255) - (rgb & 255);
        LONG d = dr * dr * 3 + dg * dg * 4 + db * db * 2;
        if (d < bd) { bd = d; best = i; }
    }
    penCache[key] = best;
    return best;
}

static inline UBYTE nearest(struct PBitMap *p, ULONG rgb)
{
    UWORD c = penCache[PEN_KEY(rgb)];
    if (cacheTab == p->rgbTab && p->rgbTab && c != 0xffff)
        return c;
    return nearest_search(p, rgb);
}

/* One source pixel to 0x00RRGGBB. */
static inline ULONG src_rgb(const UBYTE *s, UBYTE rf, const ULONG *ctab, struct PBitMap *p)
{
    switch (rf) {
    case RECTFMT_RGB:   return ((ULONG)s[0] << 16) | ((ULONG)s[1] << 8) | s[2];
    case RECTFMT_RGBA:  return ((ULONG)s[0] << 16) | ((ULONG)s[1] << 8) | s[2];
    case RECTFMT_ARGB:  return ((ULONG)s[1] << 16) | ((ULONG)s[2] << 8) | s[3];
    case RECTFMT_GREY8: return ((ULONG)s[0] << 16) | ((ULONG)s[0] << 8) | s[0];
    }
    /* LUT8: through the caller's colour table or the bitmap's palette */
    if (ctab) return ctab[s[0]] & 0xffffff;
    return p->rgbTab ? p->rgbTab[s[0]] : 0;
}

#ifndef RECTFMT_RAW
#define RECTFMT_RAW 5                   /* the destination's own pixel layout */
#endif

static UBYTE src_bpp(UBYTE rf, const struct PBitMap *p)
{
    if (rf == RECTFMT_RAW) return p->bpp;
    return (rf == RECTFMT_RGB) ? 3 : (rf == RECTFMT_RGBA || rf == RECTFMT_ARGB) ? 4 : 1;
}

/* ---- pixel arrays through a RastPort -------------------------------- */

struct ArrayCtx {
    const UBYTE *src;
    LONG  srcMod;
    UBYTE rf;                    /* RECTFMT_*                              */
    const ULONG *ctab;           /* WriteLUTPixelArray colour table        */
    WORD  sx, sy;                /* source pixel of rp (dx, dy)            */
    WORD  dx, dy;
    LONG  count;
    /* reading */
    UBYTE *dst;
};

#define rowbuf PRISM_ROWBUF        /* 4096 * 4 bytes, see prismint.h */

/* One row of source pixels into a row of the bitmap's format: row_to_16 in
 * row16.h and row_to_deep here. The source is RGB bytes (red at s[ro], green
 * at s[go], blue at s[bo], sb bytes a pixel) or, with a table, one byte a
 * pixel looked up as 0x00RRGGBB. One loop per destination format, so that the
 * format is a constant inside it: with the format looked at for every pixel,
 * CgxBenchmark's 320x240 ARGB frames went to a 16-bit ZZ9000 screen at 9 a
 * second on a 68060. */
static void row_to_deep(UBYTE fmt, const UBYTE *s, UBYTE sb, UBYTE ro, UBYTE go, UBYTE bo,
                        const ULONG *tab, UBYTE *d, WORD n)
{
    WORD x;
#define LD(F, B) case F: \
        if (tab) for (x = 0; x < n; x++, d += B) pf_put(F, tab[s[x]], d); \
        else for (x = 0; x < n; x++, s += sb, d += B) \
            pf_put(F, ((ULONG)s[ro] << 16) | ((ULONG)s[go] << 8) | s[bo], d); \
        break;
/* 0x00RRGGBB as one 32-bit pixel, the unused byte 0 as pf_put leaves it */
#define L32(F, c) ((F) == PF_ARGB32 ? (c) : (F) == PF_RGBA32 ? (c) << 8 : \
                   (((c) & 0xff) << 24) | (((c) & 0xff00) << 8) | (((c) >> 8) & 0xff00))
/* from source bytes in the pixel's own byte order, shifting by 8 at a
 * time (an immediate shift on the 68k; 16 and 24 are not) */
#define B3(a, b, c) ((((ULONG)(a) << 8 | (b)) << 8) | (c))
#define S32(F) ((F) == PF_ARGB32 ? B3(s[ro], s[go], s[bo]) : \
                (F) == PF_RGBA32 ? B3(s[ro], s[go], s[bo]) << 8 : B3(s[bo], s[go], s[ro]) << 8)
#define LL(F) case F: \
        if (tab) for (x = 0; x < n; x++) { ULONG c = tab[s[x]]; l[x] = L32(F, c); } \
        else for (x = 0; x < n; x++, s += sb) l[x] = S32(F); \
        break;
    if (fmt == PF_ARGB32 || fmt == PF_BGRA32 || fmt == PF_RGBA32) {
        ULONG *l = (ULONG *)d;
        if (fmt == PF_ARGB32 && !tab && sb == 4 && ro == 1) {   /* ARGB in: its layout, alpha cleared */
            for (x = 0; x < n; x++) l[x] = ((const ULONG *)s)[x] & 0x00ffffff;
            return;
        }
        switch (fmt) {
        LL(PF_ARGB32) LL(PF_BGRA32) LL(PF_RGBA32)
        }
        return;
    }
#undef LL
#undef S32
#undef B3
#undef L32
    switch (fmt) {
    LD(PF_RGB24, 3) LD(PF_BGR24, 3)
    }
#undef LD
}

/* The same for p96.c. first, green, last: where the source has them, red
 * or blue first. FALSE: not a layout there is a loop for. */
BOOL row_from_rgb(UBYTE fmt, const UBYTE *s, UBYTE sb, UBYTE ro, UBYTE go, UBYTE bo, UBYTE *d, WORD n)
{
    if (board_bpp(fmt) != 2) {
        if (board_bpp(fmt) < 3)
            return FALSE;
        row_to_deep(fmt, s, sb, ro, go, bo, NULL, d, n);
        return TRUE;
    }
    if (bo < ro) {
        /* blue first into a format with red on top is red first into the
         * one with blue on top: the same bits */
        UBYTE t = ro;
        ro = bo;
        bo = t;
        switch (fmt) {
        case PF_RGB565LE: fmt = PF_BGR565LE; break;
        case PF_BGR565LE: fmt = PF_RGB565LE; break;
        case PF_RGB555LE: fmt = PF_BGR555LE; break;
        case PF_BGR555LE: fmt = PF_RGB555LE; break;
        case PF_RGB565BE: fmt = R16_565BE_BLUE; break;
        case PF_RGB555BE: fmt = R16_555BE_BLUE; break;
        default: return FALSE;
        }
    }
    row_to_16(fmt, s, sb, ro, go, bo, NULL, (UWORD *)d, n);
    return TRUE;
}

static void write_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                     WORD ox, WORD oy, void *ctx)
{
    struct ArrayCtx *a = ctx;
    UBYTE sb = src_bpp(a->rf, p), ro = 0, go = 0, bo = 0;
    const ULONG *tab = NULL;
    WORD y, x, n = bx1 - bx0 + 1;

    if (n > 4096) n = 4096;
    switch (a->rf) {
    case RECTFMT_RGB: case RECTFMT_RGBA: go = 1; bo = 2; break;
    case RECTFMT_ARGB: ro = 1; go = 2; bo = 3; break;
    case RECTFMT_GREY8: case RECTFMT_RAW: break;
    default: tab = a->ctab ? a->ctab : p->rgbTab; break;       /* LUT8 */
    }
    for (y = by0; y <= by1; y++) {
        const UBYTE *s = a->src + (LONG)(a->sy + (y - oy - a->dy)) * a->srcMod +
                         (LONG)(a->sx + (bx0 - ox - a->dx)) * sb;
        UBYTE *row = p->pix + (ULONG)y * p->bpr + bx0 * p->bpp;
        if (a->rf == RECTFMT_RAW) {
            copy_row(s, row, (ULONG)n * p->bpp);           /* already our layout */
        } else if (p->bpp == 2) {
            UWORD *w = (UWORD *)rowbuf;
            if (a->rf == RECTFMT_LUT8 && !a->ctab && p->penTab)
                for (x = 0; x < n; x++) w[x] = p->penTab[s[x]];
            else if (a->rf == RECTFMT_LUT8 && !tab)
                memset(w, 0, n * 2);
            else
                row_to_16(p->fmt, s, sb, ro, go, bo, tab, w, n);
            copy_row(rowbuf, row, (ULONG)n * 2);
        } else if (p->bpp >= 3) {
            if (a->rf == RECTFMT_LUT8 && !tab)
                memset(rowbuf, 0, (ULONG)n * p->bpp);
            else
                row_to_deep(p->fmt, s, sb, ro, go, bo, tab, rowbuf, n);
            copy_row(rowbuf, row, (ULONG)n * p->bpp);
        } else {
            if (a->rf == RECTFMT_LUT8 && !a->ctab)
                CopyMem((APTR)s, rowbuf, n);
            else
                for (x = 0; x < n; x++, s += sb)
                    rowbuf[x] = nearest(p, src_rgb(s, a->rf, a->ctab, p));
            copy_row(rowbuf, row, n);
        }
        a->count += n;
    }
}

/* A row of VRAM as 0x00RRGGBB: read in one CopyMem (longs, not a byte
 * or a word a pixel off a slow board), into the top of out, and widened
 * there in place - a pixel is read before its wider result is written over
 * it. n is at most 4096. */
static void row_rgb(struct PBitMap *p, const UBYTE *vram, ULONG *out, WORD n)
{
    UBYTE b = p->bpp, *raw = (UBYTE *)out + (ULONG)(4 - b) * n;
    WORD x;
    CopyMem((APTR)vram, raw, (ULONG)n * b);
    if (b == 1) {
        if (p->rgbTab) for (x = 0; x < n; x++) out[x] = p->rgbTab[raw[x]];
        else           memset(out, 0, (ULONG)n * 4);
        return;
    }
    if (b == 2) {
        row_from_16(p->fmt, raw, out, n);
        return;
    }
#define RG(F, B) case F: for (x = 0; x < n; x++) out[x] = pf_get(F, raw + x * B); return;
    switch (p->fmt) {
    RG(PF_RGB24, 3) RG(PF_BGR24, 3) RG(PF_ARGB32, 4) RG(PF_BGRA32, 4) RG(PF_RGBA32, 4)
    }
#undef RG
    for (x = 0; x < n; x++) out[x] = pf_get(p->fmt, raw + x * b);
}

void row_to_rgb(struct PBitMap *p, const UBYTE *row, UBYTE db, UBYTE ro, UBYTE go, UBYTE bo,
                UBYTE *d, WORD n)
{
    const ULONG *c = rgbRow;
    WORD x, m;

    for (; n > 0; n -= m, row += (ULONG)m * p->bpp) {
        m = n > 4096 ? 4096 : n;
        row_rgb(p, row, rgbRow, m);
        if (db == 4 && ro == 1 && bo == 3) {   /* 0x00RRGGBB is already its layout */
            CopyMem((APTR)c, d, (ULONG)m * 4);
            d += (ULONG)m * 4;
        } else if (db == 4 && !((ULONG)d & 3)) {
            /* a long a pixel: R,G,B,0 or B,G,R,0 or 0,B,G,R */
            ULONG *l = (ULONG *)d, v;
            if (!ro)
                for (x = 0; x < m; x++) l[x] = c[x] << 8;
            else if (ro == 2)
                for (x = 0; x < m; x++) { v = c[x]; l[x] = (v << 24) | ((v & 0xff00) << 8) | ((v >> 8) & 0xff00); }
            else
                for (x = 0; x < m; x++) { v = c[x]; l[x] = ((v & 0xff) << 16) | (v & 0xff00) | (v >> 16); }
            d += (ULONG)m * 4;
        } else {
            UBYTE ao = db == 4 ? 6 - ro - go - bo : 0;
            for (x = 0; x < m; x++, d += db) {
                ULONG v = c[x];
                d[ao] = 0;                       /* (3 bytes: written over) */
                d[ro] = v >> 16; d[go] = v >> 8; d[bo] = v;
            }
        }
    }
}

static void read_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                    WORD ox, WORD oy, void *ctx)
{
    struct ArrayCtx *a = ctx;
    UBYTE db = src_bpp(a->rf, p);
    WORD y, x, x0, n = bx1 - bx0 + 1;
    const ULONG *c = rgbRow;

    for (y = by0; y <= by1; y++) {
        UBYTE *d = a->dst + (LONG)(a->sy + (y - oy - a->dy)) * a->srcMod +
                   (LONG)(a->sx + (bx0 - ox - a->dx)) * db;
        const UBYTE *row = p->pix + (ULONG)y * p->bpr + bx0 * p->bpp;
        a->count += n;
        if (a->rf == RECTFMT_RAW) {
            CopyMem((APTR)row, d, (ULONG)n * p->bpp);
            continue;
        }
        if (a->rf == RECTFMT_LUT8) {           /* pens; none on a direct-colour bitmap */
            if (p->bpp == 1) CopyMem((APTR)row, d, n);
            else             memset(d, 0, n);
            continue;
        }
        for (x0 = 0; x0 < n; x0 += 4096, row += 4096 * p->bpp) {
            WORD m = n - x0 > 4096 ? 4096 : n - x0;
            row_rgb(p, row, rgbRow, m);
            switch (a->rf) {
            case RECTFMT_RGB:
                for (x = 0; x < m; x++, d += 3) { d[0] = c[x] >> 16; d[1] = c[x] >> 8; d[2] = c[x]; }
                break;
            case RECTFMT_RGBA:
                for (x = 0; x < m; x++, d += 4) { d[0] = c[x] >> 16; d[1] = c[x] >> 8; d[2] = c[x]; d[3] = 0; }
                break;
            case RECTFMT_ARGB:                 /* 0x00RRGGBB is already its layout */
                CopyMem((APTR)c, d, (ULONG)m * 4);
                d += (ULONG)m * 4;
                break;
            default:
                for (x = 0; x < m; x++, d++)
                    *d = (((c[x] >> 16) & 255) * 77 + ((c[x] >> 8) & 255) * 151 + (c[x] & 255) * 28) >> 8;
            }
        }
    }
}

static LONG write_array(const UBYTE *src, WORD sx, WORD sy, LONG mod, struct RastPort *rp,
                        WORD dx, WORD dy, WORD w, WORD h, UBYTE rf, const ULONG *ctab)
{
    struct ArrayCtx a;
    if (!rp_ours(rp) || w <= 0 || h <= 0 || !src)
        return 0;
    a.src = src; a.srcMod = mod; a.rf = rf; a.ctab = ctab;
    a.sx = sx; a.sy = sy; a.dx = dx; a.dy = dy; a.count = 0;
    clip_rp(rp, dx, dy, dx + w - 1, dy + h - 1, write_cb, &a);
    return a.count;
}

/* ---- solid fill / invert -------------------------------------------- */

struct FillCtx { ULONG rgb; BOOL invert; };

/* 24 and 32 bits, out of line so that fill_cb's 8- and 16-bit loops keep
 * their registers. 32-bit: a long a pixel, never read for a fill;
 * inverting clears the unused byte as pf_put does. 24-bit: through rowbuf,
 * a row's worth of the colour built once, an inverted row read in one
 * CopyMem. */
static __attribute__((noinline)) void fill_deep(struct PBitMap *p, struct FillCtx *f,
                                                WORD bx0, WORD by0, WORD by1, WORD n)
{
    WORD y, x, x0, m = n > 4096 ? 4096 : n;
    ULONG v32 = 0, m32 = p->fmt == PF_ARGB32 ? 0x00ffffff : 0xffffff00;

    if (p->bpp == 4)
        pf_put(p->fmt, f->rgb, (UBYTE *)&v32);
    else if (!f->invert)
        for (x = 0; x < m; x++)
            pf_put(p->fmt, f->rgb, rowbuf + x * 3);
    for (y = by0; y <= by1; y++) {
        UBYTE *row = p->pix + (ULONG)y * p->bpr + bx0 * p->bpp;
        if (p->bpp == 4) {
            ULONG *w = (ULONG *)row;
            if (f->invert) for (x = 0; x < n; x++) w[x] = ~w[x] & m32;
            else           for (x = 0; x < n; x++) w[x] = v32;
            continue;
        }
        for (x0 = 0; x0 < n; x0 += m, row += (ULONG)m * 3) {
            ULONG k = (ULONG)(n - x0 > m ? m : n - x0) * 3;
            if (f->invert) {
                ULONG *l = (ULONG *)rowbuf;
                CopyMem(row, rowbuf, k);
                for (x = 0; x < (WORD)((k + 3) >> 2); x++) l[x] = ~l[x];
            }
            CopyMem(rowbuf, row, k);
        }
    }
}

static void fill_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                    WORD ox, WORD oy, void *ctx)
{
    struct FillCtx *f = ctx;
    WORD y, x, n = bx1 - bx0 + 1;
    UWORD v16;
    UBYTE v8;

    /* A fill on the card where it can (MUI 5 paints its backgrounds with
     * FillPixelArray): written pixel by pixel into VRAM it cost 43% of a
     * MUI 5 window opening on a ZZ9000, whose VRAM is across Zorro III.
     * The same test as p96.c's fill_cb. */
    if (!f->invert && p->inVram && BOARD_CAN(p->bd, fill) && (LONG)n * (by1 - by0 + 1) >= 12 &&
        (p->bpp <= 2 || (p->bpp == 3 && (p->bd->flags & PBF_BLIT_24)) ||
         (p->bpp == 4 && (p->bd->flags & PBF_BLIT_32)))) {
        UBYTE px[4] = { 0, 0, 0, 0 };
        ULONG v;
        if (p->bpp == 1) v = nearest(p, f->rgb);
        else {
            pf_put(p->fmt, f->rgb, px);
            v = p->bpp == 2 ? (((ULONG)px[0] << 8) | px[1]) :
                p->bpp == 3 ? (((ULONG)px[0] << 16) | ((ULONG)px[1] << 8) | px[2]) :
                (((ULONG)px[0] << 24) | ((ULONG)px[1] << 16) | ((ULONG)px[2] << 8) | px[3]);
        }
        if (pbm_fill(p, p->bpp, bx0, by0, n, by1 - by0 + 1, v) == PR_DONE)
            return;
    }
    /* InvertPixelArray on the card: minterm 0x50, the rectangle as its own
     * source. Every byte is inverted, which is what the loops below do at
     * 8, 16 and 24 bits; at 32 bits they clear the unused byte, so that
     * stays here. 200x200 at 16 bits took 54 ms on the CPU on a ZZ9000
     * (a read and a write across Zorro III per pixel). */
    if (f->invert && p->bpp <= 3 && (LONG)n * (by1 - by0 + 1) >= 64 &&
        pbm_hw_rop(p, p, bx0, by0, bx0, by0, n, by1 - by0 + 1, 0x50) == PR_DONE)
        return;
    if (p->bpp >= 3) {
        fill_deep(p, f, bx0, by0, by1, n);
        return;
    }
    v16 = rgb16(p->fmt, f->rgb >> 16, f->rgb >> 8, f->rgb);
    v8 = f->invert ? 0 : nearest(p, f->rgb);
    for (y = by0; y <= by1; y++) {
        UBYTE *row = p->pix + (ULONG)y * p->bpr + bx0 * p->bpp;
        if (p->bpp == 2) {
            UWORD *w = (UWORD *)row;
            WORD k = n;
            if (f->invert) { for (x = 0; x < n; x++) w[x] ^= 0xffff; continue; }
            /* two pixels a write: half the bus cycles into VRAM */
            if (((ULONG)w & 2) && k) { *w++ = v16; k--; }
            {
                ULONG *l = (ULONG *)w, v2 = ((ULONG)v16 << 16) | v16;
                for (x = k >> 1; x > 0; x--) *l++ = v2;
                if (k & 1) *(UWORD *)l = v16;
            }
        } else {
            if (f->invert) for (x = 0; x < n; x++) row[x] ^= 0xff;
            else           memset(row, v8, n);
        }
    }
}

/* ---- library functions ---------------------------------------------- */

static struct Library *L_Open(struct Library *base __asm("a6"))
{
    base->lib_OpenCnt++;
    base->lib_Flags &= ~LIBF_DELEXP;
    return base;
}

static BPTR L_Close(struct Library *base __asm("a6"))
{
    if (base->lib_OpenCnt)
        base->lib_OpenCnt--;
    return 0;
}

static BPTR L_Expunge(struct Library *base __asm("a6"))
{
    return 0;                   /* PrismD removes it when it quits */
}

static ULONG L_Null(void)
{
    calls[F_Private]++;
    return 0;
}

static BOOL C_IsCyberModeID(ULONG id __asm("d0"))
{
    struct PrismModeInfo mi;
    BOOL r = prism_mode_by_id(id, &mi);
    LOG(F_IsCyberModeID, "IsCyberModeID %lx -> %d\n", id, r);
    return r;
}

static ULONG C_BestCModeIDTagList(struct TagItem *tags __asm("a0"))
{
    ULONG depth = GetTagData(CYBRBIDTG_Depth, 8, tags);
    ULONG nw = GetTagData(CYBRBIDTG_NominalWidth, 640, tags);
    ULONG nh = GetTagData(CYBRBIDTG_NominalHeight, 480, tags);
    /* class: 1 = 8-bit, 2 = 15/16-bit, 3 = 24/32-bit */
    UBYTE want = (depth > 16) ? 3 : (depth > 8) ? 2 : 1, cls;
    ULONG i, best = INVALID_ID, bestArea, bigId = INVALID_ID, bigArea;
    struct PrismModeInfo mi;

    /* the smallest mode of that class at least the nominal size, else its
     * biggest; no true-colour mode on (too big for the card, or switched
     * off in PrismPrefs) falls back to 16-bit */
    for (cls = want; cls >= (want > 1 ? 2 : 1) && best == INVALID_ID; cls--) {
        bestArea = 0xffffffff;
        bigArea = 0;
        for (i = 0; prism_mode(i, &mi); i++) {
            ULONG area = (ULONG)mi.w * mi.h;
            if ((mi.bpp > 3 ? 3 : mi.bpp) != cls)
                continue;
            if (mi.w >= nw && mi.h >= nh && area < bestArea) { best = mi.id; bestArea = area; }
            if (area > bigArea) { bigId = mi.id; bigArea = area; }
        }
        if (best == INVALID_ID)
            best = bigId;
    }
    LOG(F_BestCModeID, "BestCModeID depth %lu %lux%lu -> %lx\n", depth, nw, nh, best);
    return best;
}

/* The mode requester: asl.library's screen mode requester, showing only the
 * Prism modes that fit the caller's limits. Runs on the caller's task. */
struct ModeFilter {
    ULONG minD, maxD, minW, maxW, minH, maxH;
    UWORD *models;
};

static ULONG mode_filter(struct Hook *h __asm("a0"), APTR rq __asm("a2"), ULONG id __asm("a1"))
{
    struct ModeFilter *f = h->h_Data;
    struct PrismModeInfo mi;
    UBYTE bits;

    if (!prism_mode_by_id(id, &mi))
        return FALSE;
    bits = bits_of(mi.fmt);
    if (bits < f->minD || bits > f->maxD || mi.w < f->minW || mi.w > f->maxW ||
        mi.h < f->minH || mi.h > f->maxH)
        return FALSE;
    if (f->models) {
        UWORD *m;
        for (m = f->models; *m != (UWORD)~0 && *m != pixfmt(mi.fmt); m++) ;
        if (*m == (UWORD)~0)
            return FALSE;
    }
    return TRUE;
}

static ULONG C_CModeRequestTagList(APTR req __asm("a0"), struct TagItem *tags __asm("a1"))
{
    struct Library *AslBase;
    struct ScreenModeRequester *sm;
    struct ModeFilter f;
    struct Hook hook;
    ULONG id = INVALID_ID;
    STRPTR title = (STRPTR)GetTagData(CYBRMREQ_WinTitle, (ULONG)"Select a screen mode", tags);
    STRPTR ok = (STRPTR)GetTagData(CYBRMREQ_OKText, (ULONG)"OK", tags);
    STRPTR cancel = (STRPTR)GetTagData(CYBRMREQ_CancelText, (ULONG)"Cancel", tags);
    struct Screen *scr = (struct Screen *)GetTagData(CYBRMREQ_Screen, 0, tags);

    f.minD = GetTagData(CYBRMREQ_MinDepth, 0, tags);
    f.maxD = GetTagData(CYBRMREQ_MaxDepth, 32, tags);
    f.minW = GetTagData(CYBRMREQ_MinWidth, 0, tags);
    f.maxW = GetTagData(CYBRMREQ_MaxWidth, 0xffff, tags);
    f.minH = GetTagData(CYBRMREQ_MinHeight, 0, tags);
    f.maxH = GetTagData(CYBRMREQ_MaxHeight, 0xffff, tags);
    f.models = (UWORD *)GetTagData(CYBRMREQ_CModelArray, 0, tags);
    memset(&hook, 0, sizeof(hook));
    hook.h_Entry = (ULONG (*)())mode_filter;
    hook.h_Data = &f;

    if ((AslBase = OpenLibrary("asl.library", 38))) {
        struct TagItem at[] = {
            { ASLSM_TitleText, (ULONG)title },
            { ASLSM_PositiveText, (ULONG)ok },
            { ASLSM_NegativeText, (ULONG)cancel },
            { ASLSM_FilterFunc, (ULONG)&hook },
            { scr ? ASLSM_Screen : TAG_IGNORE, (ULONG)scr },
            { TAG_DONE, 0 }
        };
        if ((sm = AllocAslRequest(ASL_ScreenModeRequest, at))) {
            if (AslRequest(sm, NULL))
                id = sm->sm_DisplayID;
            FreeAslRequest(sm);
        }
        CloseLibrary(AslBase);
    }
    LOG(F_CModeRequest, "CModeRequest depth %lu-%lu -> %lx\n", f.minD, f.maxD, id);
    return id;
}

static struct List *C_AllocCModeListTagList(struct TagItem *tags __asm("a1"))
{
    ULONG minD = GetTagData(CYBRMREQ_MinDepth, 0, tags), maxD = GetTagData(CYBRMREQ_MaxDepth, 32, tags);
    ULONG minW = GetTagData(CYBRMREQ_MinWidth, 0, tags), maxW = GetTagData(CYBRMREQ_MaxWidth, 0xffff, tags);
    ULONG minH = GetTagData(CYBRMREQ_MinHeight, 0, tags), maxH = GetTagData(CYBRMREQ_MaxHeight, 0xffff, tags);
    UWORD *models = (UWORD *)GetTagData(CYBRMREQ_CModelArray, 0, tags);
    struct List *l;
    struct PrismModeInfo mi;
    ULONG i;

    if (!(l = AllocVec(sizeof(*l), MEMF_PUBLIC | MEMF_CLEAR)))
        return NULL;
    l->lh_Head = (struct Node *)&l->lh_Tail;
    l->lh_TailPred = (struct Node *)&l->lh_Head;
    for (i = 0; prism_mode(i, &mi); i++) {
        struct CyberModeNode *n;
        UBYTE bits = bits_of(mi.fmt);
        if (bits < minD || bits > maxD || mi.w < minW || mi.w > maxW || mi.h < minH || mi.h > maxH)
            continue;
        if (models) {
            UWORD *m;
            for (m = models; *m != (UWORD)~0 && *m != pixfmt(mi.fmt); m++) ;
            if (*m == (UWORD)~0)
                continue;
        }
        if (!(n = AllocVec(sizeof(*n), MEMF_PUBLIC | MEMF_CLEAR)))
            break;
        strncpy(n->ModeText, mi.name, DISPLAYNAMELEN - 1);
        n->Node.ln_Name = n->ModeText;
        n->DisplayID = mi.id;
        n->Width = mi.w;
        n->Height = mi.h;
        n->Depth = bits;
        AddTail(l, &n->Node);
    }
    LOG(F_AllocCModeList, "AllocCModeList\n");
    return l;
}

static void C_FreeCModeList(struct List *l __asm("a0"))
{
    struct Node *n;
    if (!l)
        return;
    while ((n = RemHead(l)))
        FreeVec(n);
    FreeVec(l);
}

static ULONG C_GetCyberMapAttr(struct BitMap *bm __asm("a0"), ULONG attr __asm("d0"))
{
    struct PBitMap *p = pbm_get(bm);
    ULONG r = 0;
    if (p) {
        switch (attr) {
        case CYBRMATTR_XMOD:        r = p->bpr; break;
        case CYBRMATTR_BPPIX:       r = p->bpp; break;
        case CYBRMATTR_DISPADR:     r = (ULONG)p->pix; break;
        case CYBRMATTR_PIXFMT:      r = pixfmt(p->fmt); break;
        case CYBRMATTR_WIDTH:       r = p->w; break;
        case CYBRMATTR_HEIGHT:      r = p->h; break;
        case CYBRMATTR_DEPTH:       r = bits_of(p->fmt); break;
        case CYBRMATTR_ISCYBERGFX:  r = (ULONG)-1; break;
        case CYBRMATTR_ISLINEARMEM: r = (ULONG)-1; break;
        }
    }
    LOG(F_GetCyberMapAttr, "GetCyberMapAttr %lx %lx -> %lx\n", (ULONG)bm, attr, r);
    return r;
}

static ULONG C_GetCyberIDAttr(ULONG attr __asm("d0"), ULONG id __asm("d1"))
{
    struct PrismModeInfo mi;
    ULONG r = 0;
    if (prism_mode_by_id(id, &mi)) {
        switch (attr) {
        case CYBRIDATTR_PIXFMT: r = pixfmt(mi.fmt); break;
        case CYBRIDATTR_WIDTH:  r = mi.w; break;
        case CYBRIDATTR_HEIGHT: r = mi.h; break;
        case CYBRIDATTR_DEPTH:  r = bits_of(mi.fmt); break;
        case CYBRIDATTR_BPPIX:  r = mi.bpp; break;
        }
    }
    LOG(F_GetCyberIDAttr, "GetCyberIDAttr %lx %lx -> %lu\n", attr, id, r);
    return r;
}

static ULONG C_ReadRGBPixel(struct RastPort *rp __asm("a1"), UWORD x __asm("d0"), UWORD y __asm("d1"))
{
    struct ArrayCtx a;
    UBYTE px[4] = { 0, 0, 0, 0 };
    LOG(F_ReadRGBPixel, "ReadRGBPixel %d,%d\n", x, y);
    if (!rp_ours(rp))
        return 0;
    a.dst = px; a.srcMod = 4; a.rf = RECTFMT_ARGB; a.sx = 0; a.sy = 0; a.dx = x; a.dy = y;
    a.count = 0;
    clip_rp(rp, x, y, x, y, read_cb, &a);
    return ((ULONG)px[1] << 16) | ((ULONG)px[2] << 8) | px[3];
}

static LONG C_WriteRGBPixel(struct RastPort *rp __asm("a1"), UWORD x __asm("d0"),
                            UWORD y __asm("d1"), ULONG argb __asm("d2"))
{
    UBYTE px[4];
    LOG(F_WriteRGBPixel, "WriteRGBPixel %d,%d %lx\n", x, y, argb);
    px[0] = argb >> 24; px[1] = argb >> 16; px[2] = argb >> 8; px[3] = argb;
    return write_array(px, 0, 0, 4, rp, x, y, 1, 1, RECTFMT_ARGB, NULL) ? 0 : -1;
}

static ULONG C_ReadPixelArray(UBYTE *dst __asm("a0"), UWORD dx __asm("d0"), UWORD dy __asm("d1"),
                              UWORD dmod __asm("d2"), struct RastPort *rp __asm("a1"),
                              UWORD sx __asm("d3"), UWORD sy __asm("d4"), UWORD w __asm("d5"),
                              UWORD h __asm("d6"), UBYTE fmt __asm("d7"))
{
    struct ArrayCtx a;
    LOG(F_ReadPixelArray, "ReadPixelArray %dx%d fmt %u\n", w, h, fmt);
    if (!rp_ours(rp) || !dst)
        return 0;
    a.dst = dst; a.srcMod = dmod; a.rf = fmt; a.sx = dx; a.sy = dy; a.dx = sx; a.dy = sy;
    a.count = 0;
    clip_rp(rp, sx, sy, sx + w - 1, sy + h - 1, read_cb, &a);
    return a.count;
}

static ULONG C_WritePixelArray(UBYTE *src __asm("a0"), UWORD sx __asm("d0"), UWORD sy __asm("d1"),
                               UWORD smod __asm("d2"), struct RastPort *rp __asm("a1"),
                               UWORD dx __asm("d3"), UWORD dy __asm("d4"), UWORD w __asm("d5"),
                               UWORD h __asm("d6"), UBYTE fmt __asm("d7"))
{
    LOG(F_WritePixelArray, "WritePixelArray %dx%d at %d,%d fmt %u mod %u\n", w, h, dx, dy, fmt, smod);
    return write_array(src, sx, sy, smod, rp, dx, dy, w, h, fmt, NULL);
}

static ULONG C_WriteLUTPixelArray(UBYTE *src __asm("a0"), UWORD sx __asm("d0"), UWORD sy __asm("d1"),
                                  UWORD smod __asm("d2"), struct RastPort *rp __asm("a1"),
                                  ULONG *ctab __asm("a2"), UWORD dx __asm("d3"),
                                  UWORD dy __asm("d4"), UWORD w __asm("d5"), UWORD h __asm("d6"),
                                  UBYTE ctf __asm("d7"))
{
    LOG(F_WriteLUTPixelArray, "WriteLUTPixelArray %dx%d\n", w, h);
    return write_array(src, sx, sy, smod, rp, dx, dy, w, h, RECTFMT_LUT8, ctab);
}

static LONG C_ScalePixelArray(UBYTE *src __asm("a0"), UWORD sw __asm("d0"), UWORD sh __asm("d1"),
                              UWORD smod __asm("d2"), struct RastPort *rp __asm("a1"),
                              UWORD dx __asm("d3"), UWORD dy __asm("d4"), UWORD dw __asm("d5"),
                              UWORD dh __asm("d6"), UBYTE fmt __asm("d7"))
{
    UBYTE sb, *line;
    UWORD x, *col;
    ULONG y, y2;
    LONG n = 0;

    LOG(F_ScalePixelArray, "ScalePixelArray %dx%d -> %dx%d fmt %u\n", sw, sh, dw, dh, fmt);
    if (!rp_ours(rp) || !src || !sw || !sh || !dw || !dh)
        return 0;
    sb = src_bpp(fmt, pbm_get(rp->BitMap));
    /* one scaled line at a time, drawn with WritePixelArray's code. The
     * source column of each destination column is worked out once, and a
     * source line that fills several destination lines is scaled once
     * (CgxBenchmark's 320x240 to full screen test: it was a library call
     * per pixel before, and minutes per frame on a 68030). */
    if (!(line = AllocVec((ULONG)dw * sb + (ULONG)dw * sizeof(UWORD), MEMF_ANY)))
        return 0;
    col = (UWORD *)(line + (((ULONG)dw * sb + 1) & ~1UL));
    for (x = 0; x < dw; x++)
        col[x] = (ULONG)x * sw / dw;
    /* the destination lines one source line fills are written in one call,
     * the line repeated with a modulo of 0 (not a clip walk per line) */
    for (y = 0; y < dh; y = y2) {
        ULONG srow = y * sh / dh;
        y2 = ((srow + 1) * dh + sh - 1) / sh;
        if (y2 > dh)
            y2 = dh;
        {
            const UBYTE *s = src + srow * smod;
            if (sb == 1) {
                for (x = 0; x < dw; x++) line[x] = s[col[x]];
            } else if (sb == 2) {
                for (x = 0; x < dw; x++) ((UWORD *)line)[x] = ((const UWORD *)s)[col[x]];
            } else if (sb == 4) {
                for (x = 0; x < dw; x++) ((ULONG *)line)[x] = ((const ULONG *)s)[col[x]];
            } else {
                UBYTE *d = line;
                for (x = 0; x < dw; x++, d += 3) {
                    const UBYTE *q = s + (ULONG)col[x] * 3;
                    d[0] = q[0]; d[1] = q[1]; d[2] = q[2];
                }
            }
        }
        n += write_array(line, 0, 0, 0, rp, dx, dy + y, dw, y2 - y, fmt, NULL);
    }
    FreeVec(line);
    return n;
}

static ULONG C_MovePixelArray(UWORD sx __asm("d0"), UWORD sy __asm("d1"), struct RastPort *rp __asm("a1"),
                              UWORD dx __asm("d2"), UWORD dy __asm("d3"), UWORD w __asm("d4"),
                              UWORD h __asm("d5"))
{
    LOG(F_MovePixelArray, "MovePixelArray %dx%d\n", w, h);
    ClipBlit(rp, sx, sy, rp, dx, dy, w, h, 0xc0);
    return (ULONG)w * h;
}

static ULONG C_InvertPixelArray(struct RastPort *rp __asm("a1"), UWORD x __asm("d0"),
                                UWORD y __asm("d1"), UWORD w __asm("d2"), UWORD h __asm("d3"))
{
    struct FillCtx f;
    LOG(F_InvertPixelArray, "InvertPixelArray %dx%d\n", w, h);
    if (!rp_ours(rp) || !w || !h)
        return 0;
    f.rgb = 0; f.invert = TRUE;
    clip_rp(rp, x, y, x + w - 1, y + h - 1, fill_cb, &f);
    return (ULONG)w * h;
}

static ULONG C_FillPixelArray(struct RastPort *rp __asm("a1"), UWORD x __asm("d0"),
                              UWORD y __asm("d1"), UWORD w __asm("d2"), UWORD h __asm("d3"),
                              ULONG argb __asm("d4"))
{
    struct FillCtx f;
    LOG(F_FillPixelArray, "FillPixelArray %dx%d %lx\n", w, h, argb);
    if (!rp_ours(rp) || !w || !h)
        return 0;
    f.rgb = argb & 0xffffff; f.invert = FALSE;
    clip_rp(rp, x, y, x + w - 1, y + h - 1, fill_cb, &f);
    return (ULONG)w * h;
}

/* DoCDrawMethod: the hook gets every visible piece of the RastPort. */
struct DrawCtx { struct Hook *hook; struct RastPort *rp; };

static void draw_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                    WORD ox, WORD oy, void *ctx)
{
    struct DrawCtx *d = ctx;
    struct CDrawMsg m;
    m.cdm_MemPtr = p->pix + (ULONG)by0 * p->bpr + bx0 * p->bpp;
    m.cdm_offx = bx0 - ox;
    m.cdm_offy = by0 - oy;
    m.cdm_xsize = bx1 - bx0 + 1;
    m.cdm_ysize = by1 - by0 + 1;
    m.cdm_BytesPerRow = p->bpr;
    m.cdm_BytesPerPix = p->bpp;
    m.cdm_ColorModel = pixfmt(p->fmt);
    CallHookPkt(d->hook, d->rp, &m);
}

static void C_DoCDrawMethodTagList(struct Hook *hook __asm("a0"), struct RastPort *rp __asm("a1"),
                                   struct TagItem *tags __asm("a2"))
{
    struct DrawCtx d;
    WORD w, h;
    LOG(F_DoCDrawMethod, "DoCDrawMethod\n");
    if (!hook || !rp_ours(rp))
        return;
    if (rp->Layer) {
        w = rp->Layer->bounds.MaxX - rp->Layer->bounds.MinX + 1;
        h = rp->Layer->bounds.MaxY - rp->Layer->bounds.MinY + 1;
    } else {
        struct PBitMap *p = pbm_get(rp->BitMap);
        w = p->w;
        h = p->h;
    }
    d.hook = hook;
    d.rp = rp;
    clip_rp(rp, 0, 0, w - 1, h - 1, draw_cb, &d);
}

static void C_CVideoCtrlTagList(struct ViewPort *vp __asm("a0"), struct TagItem *tags __asm("a1"))
{
    struct TagItem *ti, *tl = tags;

    LOG(F_CVideoCtrl, "CVideoCtrl\n");
    while ((ti = NextTagItem(&tl)))
        /* DPMS_ON to DPMS_OFF are 0 to 3; setPower's 1 is black, syncs on */
        if (ti->ti_Tag == SETVC_DPMSLevel && ti->ti_Data <= DPMS_OFF)
            prism_dpms(vp, ti->ti_Data ? ti->ti_Data + 1 : 0);
}

static APTR C_LockBitMapTagList(APTR bm __asm("a0"), struct TagItem *tags __asm("a1"))
{
    struct PBitMap *p = pbm_get(bm);
    struct TagItem *ti, *tl = tags;

    LOG(F_LockBitMap, "LockBitMap %lx -> %s\n", (ULONG)bm, p ? "ours" : "not ours");
    if (!p)
        return NULL;
    /* the caller gets the pixels' address: they must not move (VRAM
     * paging) until UnLockBitMap */
    LOCK_FOR(p);
    p->locks++;
    UNLOCK();
    while ((ti = NextTagItem(&tl))) {
        ULONG *v = (ULONG *)ti->ti_Data;
        if (!v)
            continue;
        switch (ti->ti_Tag) {
        case LBMI_WIDTH:       *v = p->w; break;
        case LBMI_HEIGHT:      *v = p->h; break;
        case LBMI_DEPTH:       *v = bits_of(p->fmt); break;
        case LBMI_PIXFMT:      *v = pixfmt(p->fmt); break;
        case LBMI_BYTESPERPIX: *v = p->bpp; break;
        case LBMI_BYTESPERROW: *v = p->bpr; break;
        case LBMI_BASEADDRESS: *v = (ULONG)p->pix; break;
        }
    }
    /* the caller writes the pixels itself: no blit may be running */
    if (p->inVram && p->bd->waitBlit) {
        LOCK_FOR(p);
        p->bd->waitBlit(p->bd);
        UNLOCK();
    }
    return p;
}

static void unlock_pbm(APTR handle)
{
    struct PBitMap *p = handle;
    ObtainSemaphore(&lock);              /* unlocking touches no pixels... */
    if (p && pbm_live(p) && p->locks)    /* (a freed handle is never read) */
        p->locks--;
    pixelGen++;                          /* ...but the client may have written them */
    UNLOCK();
}

static void C_UnLockBitMap(APTR handle __asm("a0"))
{
    LOG(F_UnLockBitMap, "UnLockBitMap\n");
    unlock_pbm(handle);
}

static void C_UnLockBitMapTagList(APTR handle __asm("a0"), struct TagItem *tags __asm("a1"))
{
    LOG(F_UnLockBitMapTags, "UnLockBitMapTagList\n");
    unlock_pbm(handle);
}

/* ExtractColor: a 1-bit mask of the pixels that have a colour. */
struct ExtractCtx { struct BitMap *mask; ULONG colour; WORD x0, y0; };

static void extract_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                       WORD ox, WORD oy, void *ctx)
{
    struct ExtractCtx *e = ctx;
    WORD x, y;
    for (y = by0; y <= by1; y++) {
        const UBYTE *row = p->pix + (ULONG)y * p->bpr;
        UBYTE *mrow = e->mask->Planes[0] + (ULONG)(y - oy - e->y0) * e->mask->BytesPerRow;
        for (x = bx0; x <= bx1; x++) {
            ULONG c = (p->bpp >= 2) ? pf_get(p->fmt, row + x * p->bpp) : row[x];
            WORD mx = x - ox - e->x0;
            if (c == e->colour)
                mrow[mx >> 3] |= 0x80 >> (mx & 7);
        }
    }
}

static ULONG C_ExtractColor(struct RastPort *rp __asm("a0"), struct BitMap *bm __asm("a1"),
                            ULONG colour __asm("d0"), ULONG sx __asm("d1"), ULONG sy __asm("d2"),
                            ULONG w __asm("d3"), ULONG h __asm("d4"))
{
    struct ExtractCtx e;
    LOG(F_ExtractColor, "ExtractColor %lux%lu\n", w, h);
    if (!rp_ours(rp) || !bm || !bm->Planes[0])
        return FALSE;
    e.mask = bm; e.colour = colour & 0xffffff; e.x0 = sx; e.y0 = sy;
    clip_rp(rp, sx, sy, sx + w - 1, sy + h - 1, extract_cb, &e);
    return TRUE;
}

/* ---- the alpha and processing calls (CyberGraphX 43 and later) ------ */

/* One pixel of any Prism bitmap as 0x00RRGGBB, and back. 8-bit bitmaps go
 * through their palette and the nearest pen; a 32-bit pixel keeps its alpha
 * byte (pf_put would clear it). Caller holds the lock. */
static ULONG px_get(struct PBitMap *p, const UBYTE *d)
{
    if (p->bpp == 1)
        return p->rgbTab ? p->rgbTab[*d] : 0;
    return pf_get(p->fmt, d);
}

static UBYTE alpha_at(UBYTE fmt)
{
    return fmt == PF_ARGB32 ? 0 : (fmt == PF_BGRA32 || fmt == PF_RGBA32) ? 3 : 0xff;
}

static void px_put(struct PBitMap *p, ULONG c, UBYTE *d)
{
    UBYTE ai = alpha_at(p->fmt), a = 0;
    if (p->bpp == 1) {
        *d = nearest(p, c);
        return;
    }
    if (ai != 0xff)
        a = d[ai];
    pf_put(p->fmt, c, d);
    if (ai != 0xff)
        d[ai] = a;
}

/* c over d with alpha a (0-255), each channel rounded to the nearest: blend1()
 * in div.h, two MULU.W and no division. */
static ULONG blend(ULONG d, ULONG c, ULONG a)
{
    UWORD na;
    if (a >= 255) return c & 0xffffff;
    if (!a) return d;
    na = 255 - a;
    return ((ULONG)blend1((UBYTE)(d >> 16), (UBYTE)(c >> 16), na, a) << 16) |
           ((ULONG)blend1((UBYTE)(d >> 8), (UBYTE)(c >> 8), na, a) << 8) |
           blend1((UBYTE)d, (UBYTE)c, na, a);
}

struct AlphaCtx {
    const UBYTE *src;            /* ARGB pixels, or 8-bit alpha values     */
    LONG  srcMod;
    WORD  sx, sy, dx, dy;
    ULONG ga;                    /* global alpha, 0-255                    */
    ULONG colour;                /* BltTemplateAlpha: the pen's colour     */
    BOOL  tmpl;
    LONG  count;
};

static void alpha_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                     WORD ox, WORD oy, void *ctx)
{
    struct AlphaCtx *a = ctx;
    UBYTE sb = a->tmpl ? 1 : 4;
    WORD x, y;
    for (y = by0; y <= by1; y++) {
        const UBYTE *s = a->src + (LONG)(a->sy + (y - oy - a->dy)) * a->srcMod +
                         (LONG)(a->sx + (bx0 - ox - a->dx)) * sb;
        UBYTE *d = p->pix + (ULONG)y * p->bpr + bx0 * p->bpp;
        for (x = bx0; x <= bx1; x++, s += sb, d += p->bpp) {
            ULONG al = div255(s[0] * (UBYTE)a->ga);
            ULONG c = a->tmpl ? a->colour : ((ULONG)s[1] << 16) | ((ULONG)s[2] << 8) | s[3];
            if (al)
                px_put(p, blend(px_get(p, d), c, al), d);
        }
        a->count += bx1 - bx0 + 1;
    }
}

/* WritePixelArrayAlpha: ARGB source pixels blended in by their own alpha,
 * scaled by the global alpha (its top 8 bits: 0xffffffff = as they are). */
static ULONG C_WritePixelArrayAlpha(UBYTE *src __asm("a0"), UWORD sx __asm("d0"), UWORD sy __asm("d1"),
                                    UWORD smod __asm("d2"), struct RastPort *rp __asm("a1"),
                                    UWORD dx __asm("d3"), UWORD dy __asm("d4"), UWORD w __asm("d5"),
                                    UWORD h __asm("d6"), ULONG galpha __asm("d7"))
{
    struct AlphaCtx a;
    LOG(F_WritePixelArrayAlpha, "WritePixelArrayAlpha %dx%d at %d,%d alpha %lx\n", w, h, dx, dy, galpha);
    if (!rp_ours(rp) || !src || !w || !h || !(galpha >> 24))
        return 0;
    a.src = src; a.srcMod = smod; a.sx = sx; a.sy = sy; a.dx = dx; a.dy = dy;
    a.ga = galpha >> 24; a.tmpl = FALSE; a.count = 0;
    clip_rp(rp, dx, dy, dx + w - 1, dy + h - 1, alpha_cb, &a);
    return a.count;
}

/* BltTemplateAlpha: the RastPort's foreground colour, blended in through an
 * array of 8-bit alpha values (anti-aliased text, mostly). */
static void C_BltTemplateAlpha(UBYTE *src __asm("a0"), LONG sx __asm("d0"), LONG smod __asm("d1"),
                               struct RastPort *rp __asm("a1"), LONG dx __asm("d2"),
                               LONG dy __asm("d3"), LONG w __asm("d4"), LONG h __asm("d5"))
{
    struct AlphaCtx a;
    struct PBitMap *p;
    LOG(F_BltTemplateAlpha, "BltTemplateAlpha %ldx%ld at %ld,%ld\n", w, h, dx, dy);
    if (!rp_ours(rp) || !src || w <= 0 || h <= 0)
        return;
    p = pbm_get(rp->BitMap);
    a.src = src; a.srcMod = smod; a.sx = sx; a.sy = 0; a.dx = dx; a.dy = dy;
    a.ga = 255; a.tmpl = TRUE; a.count = 0;
    a.colour = p->rgbTab ? p->rgbTab[rp->FgPen & 255] : 0xffffff;
    clip_rp(rp, dx, dy, dx + w - 1, dy + h - 1, alpha_cb, &a);
}

#ifndef POP_BRIGHTEN
#define POP_BRIGHTEN   0
#define POP_DARKEN     1
#define POP_SETALPHA   2
#define POP_TINT       3
#define POP_BLUR       4
#define POP_COLOR2GREY 5
#define POP_NEGATIVE   6
#define POP_NEGFADE    7
#define POP_TINTFADE   8
#define POP_GRADIENT   9
#define POP_SHIFTRGB   10
#define GRADTYPE_HORIZONTAL   0
#define GRADTYPE_VERTICAL     1
#define GRADTYPE_RECTANGLE    2
#define GRADTYPE_LINEAR_ANGLE 3
#define GRADTYPE_RADIAL       4
#define PPAOPTAG_FADEFULLSCALE 0x85231020
#define PPAOPTAG_FADEOFFSET    0x85231021
#define PPAOPTAG_GRADIENTTYPE  0x85231022
#define PPAOPTAG_GRADCOLOR1    0x85231023
#define PPAOPTAG_GRADCOLOR2    0x85231024
#define PPAOPTAG_GRADSYMCENTER 0x85231026
#endif

struct ProcCtx {
    ULONG op;
    LONG  value;
    WORD  x0, y0, w, h;          /* the operation's rectangle, RastPort coordinates */
    ULONG c1, c2;                /* gradient colours                        */
    UBYTE grad;                  /* GRADTYPE_*                              */
    LONG  full, offset;          /* gradient/fade length and start, pixels  */
    LONG  count;
};

static UBYTE clamp8(LONG v)
{
    return v < 0 ? 0 : v > 255 ? 255 : (UBYTE)v;
}

/* where a pixel lies along a fade or gradient, 0-255 */
static ULONG along(const struct ProcCtx *c, WORD rx, WORD ry, BOOL vertical)
{
    LONG pos = vertical ? ry : rx, len = vertical ? c->h : c->w;
    if (c->full > 0) { len = c->full; pos -= c->offset; }
    if (len <= 1) return 0;
    if (pos <= 0) return 0;
    if (pos >= len - 1) return 255;
    return (ULONG)(pos * 255 / (len - 1));
}

static ULONG grad_t(const struct ProcCtx *c, WORD rx, WORD ry)
{
    switch (c->grad) {
    case GRADTYPE_VERTICAL:
        return along(c, rx, ry, TRUE);
    case GRADTYPE_RECTANGLE: case GRADTYPE_RADIAL: {
        /* 0 in the middle, 255 at the edge (rectangle: the nearer edge) */
        LONG hw = c->w / 2 ? c->w / 2 : 1, hh = c->h / 2 ? c->h / 2 : 1;
        LONG ax = rx - c->w / 2, ay = ry - c->h / 2, tx, ty;
        if (ax < 0) ax = -ax;
        if (ay < 0) ay = -ay;
        tx = ax * 255 / hw; ty = ay * 255 / hh;
        if (c->grad == GRADTYPE_RECTANGLE)
            return clamp8(tx > ty ? tx : ty);
        {
            ULONG d2 = (ULONG)(tx * tx + ty * ty), r = 0, bit = 1UL << 16;
            while (bit) {                           /* integer square root */
                if (d2 >= r + bit) { d2 -= r + bit; r = (r >> 1) + bit; }
                else r >>= 1;
                bit >>= 2;
            }
            return clamp8(r);
        }
    }
    }
    return along(c, rx, ry, FALSE);        /* horizontal (and linear angle) */
}

static ULONG grey(ULONG c)
{
    ULONG l = (((c >> 16) & 255) * 77 + ((c >> 8) & 255) * 151 + (c & 255) * 28) >> 8;
    return (l << 16) | (l << 8) | l;
}

static ULONG proc_pixel(const struct ProcCtx *c, ULONG px, WORD rx, WORD ry)
{
    LONG v = c->value;
    switch (c->op) {
    case POP_BRIGHTEN: case POP_DARKEN:
        if (c->op == POP_DARKEN) v = -v;
        return ((ULONG)clamp8(((px >> 16) & 255) + v) << 16) |
               ((ULONG)clamp8(((px >> 8) & 255) + v) << 8) | clamp8((px & 255) + v);
    case POP_TINT:
        /* the colour's alpha says how strongly; none given = half */
        return blend(px, c->value, (ULONG)c->value >> 24 ? (ULONG)c->value >> 24 : 128);
    case POP_COLOR2GREY:
        return grey(px);
    case POP_NEGATIVE:
        return px ^ 0xffffff;
    case POP_NEGFADE:
        return blend(px, px ^ 0xffffff, along(c, rx, ry, FALSE));
    case POP_TINTFADE:
        return blend(px, c->value, along(c, rx, ry, FALSE));
    case POP_GRADIENT:
        return blend(c->c1, c->c2, grad_t(c, rx, ry));
    case POP_SHIFTRGB:
        return ((px & 0xff) << 16) | ((px >> 8) & 0xffff);   /* r,g,b -> b,r,g */
    }
    return px;
}

static void proc_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                    WORD ox, WORD oy, void *ctx)
{
    struct ProcCtx *c = ctx;
    WORD x, y;
    if (c->op == POP_TINT) {
        /* one colour over the rectangle with one alpha: the card's, where
         * its driver has a blend that gives blend()'s pixels (boardops.h) */
        ULONG a = (ULONG)c->value >> 24 ? (ULONG)c->value >> 24 : 128;
        if (a < 255 && (LONG)(bx1 - bx0 + 1) * (by1 - by0 + 1) >= 64 &&
            pbm_hw_blend(p, NULL, 0, 0, bx0, by0, bx1 - bx0 + 1, by1 - by0 + 1,
                         (ULONG)c->value & 0xffffff, (UBYTE)a) == PR_DONE) {
            c->count += (LONG)(bx1 - bx0 + 1) * (by1 - by0 + 1);
            return;
        }
    }
    if (c->op == POP_SETALPHA) {
        UBYTE ai = alpha_at(p->fmt);
        if (ai != 0xff && p->bpp == 4)
            for (y = by0; y <= by1; y++) {
                UBYTE *d = p->pix + (ULONG)y * p->bpr + bx0 * 4 + ai;
                for (x = bx0; x <= bx1; x++, d += 4)
                    *d = clamp8(c->value);
            }
        c->count += (LONG)(bx1 - bx0 + 1) * (by1 - by0 + 1);
        return;
    }
    if (c->op == POP_BLUR) {
        /* a box blur over this visible piece, rows then columns, radius 1-8
         * from the value (0-255) */
        WORD n = bx1 - bx0 + 1, m = by1 - by0 + 1, r = 1 + div255(clamp8(c->value) * 7), i;
        ULONG *buf = AllocVec((ULONG)n * m * sizeof(ULONG), MEMF_ANY), *line;
        if (!buf)
            return;
        for (y = 0; y < m; y++)
            for (x = 0; x < n; x++)
                buf[y * n + x] = px_get(p, p->pix + (ULONG)(by0 + y) * p->bpr + (bx0 + x) * p->bpp);
        for (i = 0; i < 2; i++) {                  /* i 0: along rows, 1: along columns */
            WORD len = i ? m : n, cnt = i ? n : m, k;
            LONG step = i ? n : 1, lstep = i ? 1 : n;
            line = (ULONG *)PRISM_ROWBUF;
            if (len > 4096) break;
            for (k = 0; k < cnt; k++) {
                ULONG *row = buf + k * lstep;
                for (x = 0; x < len; x++) {
                    LONG sr = 0, sg = 0, sbl = 0, cn = 0, j;
                    for (j = x - r; j <= x + r; j++) {
                        ULONG q = row[(j < 0 ? 0 : j >= len ? len - 1 : j) * step];
                        sr += (q >> 16) & 255; sg += (q >> 8) & 255; sbl += q & 255; cn++;
                    }
                    line[x] = ((ULONG)(sr / cn) << 16) | ((ULONG)(sg / cn) << 8) | (ULONG)(sbl / cn);
                }
                for (x = 0; x < len; x++)
                    row[x * step] = line[x];
            }
        }
        for (y = 0; y < m; y++)
            for (x = 0; x < n; x++)
                px_put(p, buf[y * n + x], p->pix + (ULONG)(by0 + y) * p->bpr + (bx0 + x) * p->bpp);
        FreeVec(buf);
        c->count += (LONG)n * m;
        return;
    }
    for (y = by0; y <= by1; y++) {
        UBYTE *d = p->pix + (ULONG)y * p->bpr + bx0 * p->bpp;
        WORD ry = y - oy - c->y0;
        for (x = bx0; x <= bx1; x++, d += p->bpp)
            px_put(p, proc_pixel(c, px_get(p, d), x - ox - c->x0, ry), d);
        c->count += bx1 - bx0 + 1;
    }
}

/* ProcessPixelArray: brighten, darken, tint, blur, grey, negative, fades,
 * gradients, set alpha and channel shift over a rectangle of a RastPort. */
static ULONG C_ProcessPixelArray(struct RastPort *rp __asm("a1"), ULONG x __asm("d0"), ULONG y __asm("d1"),
                                 ULONG w __asm("d2"), ULONG h __asm("d3"), ULONG op __asm("d4"),
                                 LONG value __asm("d5"), struct TagItem *tags __asm("a2"))
{
    struct ProcCtx c;
    LOG(F_ProcessPixelArray, "ProcessPixelArray %lux%lu at %lu,%lu op %lu value %ld\n", w, h, x, y, op, value);
    if (!rp_ours(rp) || !w || !h || op > POP_SHIFTRGB)
        return 0;
    memset(&c, 0, sizeof(c));
    c.op = op; c.value = value; c.x0 = x; c.y0 = y; c.w = w; c.h = h;
    c.grad = GetTagData(PPAOPTAG_GRADIENTTYPE, GRADTYPE_HORIZONTAL, tags);
    c.c1 = GetTagData(PPAOPTAG_GRADCOLOR1, 0, tags) & 0xffffff;
    c.c2 = GetTagData(PPAOPTAG_GRADCOLOR2, 0xffffff, tags) & 0xffffff;
    c.full = GetTagData(PPAOPTAG_FADEFULLSCALE, 0, tags);
    c.offset = GetTagData(PPAOPTAG_FADEOFFSET, 0, tags);
    clip_rp(rp, x, y, x + w - 1, y + h - 1, proc_cb, &c);
    return c.count;
}

static APTR funcs[] = {
    (APTR)L_Open, (APTR)L_Close, (APTR)L_Expunge, (APTR)L_Null,
    (APTR)L_Null, (APTR)L_Null, (APTR)L_Null, (APTR)L_Null,           /* private 1-4 */
    (APTR)C_IsCyberModeID,
    (APTR)C_BestCModeIDTagList,
    (APTR)C_CModeRequestTagList,
    (APTR)C_AllocCModeListTagList,
    (APTR)C_FreeCModeList,
    (APTR)L_Null,                                                     /* private 5 */
    (APTR)C_ScalePixelArray,
    (APTR)C_GetCyberMapAttr,
    (APTR)C_GetCyberIDAttr,
    (APTR)C_ReadRGBPixel,
    (APTR)C_WriteRGBPixel,
    (APTR)C_ReadPixelArray,
    (APTR)C_WritePixelArray,
    (APTR)C_MovePixelArray,
    (APTR)L_Null,                                                     /* private 6 */
    (APTR)C_InvertPixelArray,
    (APTR)C_FillPixelArray,
    (APTR)C_DoCDrawMethodTagList,
    (APTR)C_CVideoCtrlTagList,
    (APTR)C_LockBitMapTagList,
    (APTR)C_UnLockBitMap,
    (APTR)C_UnLockBitMapTagList,
    (APTR)C_ExtractColor,
    (APTR)L_Null,                                                     /* private 7 */
    (APTR)C_WriteLUTPixelArray,
    (APTR)L_Null, (APTR)L_Null,                                       /* private 8-9 */
    (APTR)C_WritePixelArrayAlpha,                                     /* -216 */
    (APTR)C_BltTemplateAlpha,                                         /* -222 */
    (APTR)C_ProcessPixelArray,                                        /* -228 */
    (APTR)-1
};

BOOL cgx_init(void)
{
    struct Library *lib;

    Forbid();
    lib = (struct Library *)FindName(&SysBase->LibList, libName);
    Permit();
    if (lib) {
        dbg("cgx: a cybergraphics.library is already running - not adding ours\n");
        return FALSE;
    }
    if (!(cgxBase = MakeLibrary(funcs, NULL, NULL, sizeof(struct Library), 0)))
        return FALSE;
    cgxBase->lib_Node.ln_Type = NT_LIBRARY;
    cgxBase->lib_Node.ln_Name = libName;
    cgxBase->lib_Flags = LIBF_SUMUSED | LIBF_CHANGED;
    cgxBase->lib_Version = 43;
    cgxBase->lib_Revision = 0;
    cgxBase->lib_IdString = libId;
    AddLibrary(cgxBase);
    Forbid();
    if (!FindSemaphore((STRPTR)libName)) {
        cgxSem.ss_Link.ln_Name = libName;
        AddSemaphore(&cgxSem);
        cgxSemAdded = TRUE;
    }
    Permit();
    return TRUE;
}

BOOL cgx_remove(void)
{
    ULONG i;
    if (!cgxBase)
        return TRUE;
    Forbid();
    if (cgxBase->lib_OpenCnt || (cgxSemAdded && (cgxSem.ss_NestCount || cgxSem.ss_QueueCount >= 0))) {
        Permit();
        return FALSE;
    }
    if (cgxSemAdded) {
        RemSemaphore(&cgxSem);
        cgxSemAdded = FALSE;
    }
    Remove(&cgxBase->lib_Node);
    Permit();
    for (i = 0; i < F_COUNT; i++)
        if (calls[i])
            dbg("cgx: function %lu called %u times\n", i, calls[i]);
    FreeMem((UBYTE *)cgxBase - cgxBase->lib_NegSize, cgxBase->lib_NegSize + cgxBase->lib_PosSize);
    cgxBase = NULL;
    return TRUE;
}
