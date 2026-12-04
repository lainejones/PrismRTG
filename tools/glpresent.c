/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * glpresent [MODEID=$7A000101] : what a 3D library that draws straight
 * into the screen needs from Prism's Picasso96API.library. The ZZ9000's
 * MiniGL (midwan) presents a frame like this: p96LockBitMap() on the
 * window's bitmap, and when the address it gets lies in the board's
 * memory, the card's ARM writes the frame there in the screen's own
 * RGBFormat (the 68k never touches the pixels); otherwise it falls back to
 * p96WritePixelArray(). Its newer firmware may also write just after
 * p96UnlockBitMap() returns.
 *
 * On a screen of its own in MODEID this checks that a displayed screen's
 * bitmap reports a board address and a format matching its depth, that the
 * lock hands out the same address, pitch and format, and that pixels
 * written through that address - inside the lock and after it - are the
 * ones graphics.library then copies and reads, and stay put while it
 * draws elsewhere. Format-agnostic: the bytes written are bytes graphics
 * itself put there for another pen. Prints each check and
 * "glpresent: N of M checks failed".
 */
#include <exec/types.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/dos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/p96api.h"

struct IntuitionBase *IntuitionBase;
struct GfxBase *GfxBase;
static struct Library *P96Base;

#define P96CALL(off) "jsr -" #off "(%%a6)"
#define RA(t, n, r, v) register t n __asm(r) = (v)

static ULONG p96GetBitMapAttr(struct BitMap *bm, ULONG attr)
{
    RA(ULONG, d0, "d0", attr); RA(struct BitMap *, a0, "a0", bm); RA(struct Library *, a6, "a6", P96Base);
    __asm volatile (P96CALL(42) : "+r"(d0), "+r"(a0) : "r"(a6) : "d1", "a1", "cc", "memory");
    return d0;
}
static LONG p96LockBitMap(struct BitMap *bm, UBYTE *buf, ULONG size)
{
    RA(ULONG, d0, "d0", size); RA(struct BitMap *, a0, "a0", bm); RA(UBYTE *, a1, "a1", buf);
    RA(struct Library *, a6, "a6", P96Base);
    __asm volatile (P96CALL(48) : "+r"(d0), "+r"(a0), "+r"(a1) : "r"(a6) : "d1", "cc", "memory");
    return d0;
}
static void p96UnlockBitMap(struct BitMap *bm, LONG lock)
{
    RA(ULONG, d0, "d0", lock); RA(struct BitMap *, a0, "a0", bm); RA(struct Library *, a6, "a6", P96Base);
    __asm volatile (P96CALL(54) : "+r"(d0), "+r"(a0) : "r"(a6) : "d1", "a1", "cc", "memory");
}

static int checks, failed;

static void check(const char *what, BOOL ok)
{
    checks++;
    if (!ok)
        failed++;
    printf("  %-4s %s\n", ok ? "ok" : "FAIL", what);
}

/* the test rectangles: 32x8 pixels each */
#define RW 32
#define RH 8

static UBYTE *mem;
static LONG bpr, bpp;

static volatile UBYTE *at(WORD x, WORD y)
{
    return (volatile UBYTE *)mem + (LONG)y * bpr + (LONG)x * bpp;
}

/* every pixel of the rectangle at x,y holds these bytes? */
static BOOL holds(WORD x, WORD y, const UBYTE *px)
{
    WORD i, j, k;
    for (j = 0; j < RH; j++)
        for (i = 0; i < RW; i++)
            for (k = 0; k < bpp; k++)
                if (at(x + i, y + j)[k] != px[k])
                    return FALSE;
    return TRUE;
}

/* write the bytes into every pixel of the rectangle, as the card's ARM would */
static void put(WORD x, WORD y, const UBYTE *px)
{
    WORD i, j, k;
    for (j = 0; j < RH; j++)
        for (i = 0; i < RW; i++)
            for (k = 0; k < bpp; k++)
                at(x + i, y + j)[k] = px[k];
}

static BOOL format_fits(ULONG f, LONG b)
{
    switch (b) {
    case 1: return f == RGBFB_CLUT;
    case 2: return f == RGBFB_R5G6B5PC || f == RGBFB_R5G5B5PC || f == RGBFB_R5G6B5 ||
                   f == RGBFB_R5G5B5 || f == RGBFB_B5G6R5PC || f == RGBFB_B5G5R5PC;
    case 3: return f == RGBFB_R8G8B8 || f == RGBFB_B8G8R8;
    case 4: return f == RGBFB_A8R8G8B8 || f == RGBFB_A8B8G8R8 || f == RGBFB_R8G8B8A8 ||
                   f == RGBFB_B8G8R8A8;
    }
    return FALSE;
}

int main(void)
{
    LONG args[1] = { 0 };
    struct RDArgs *rd;
    struct Screen *s = NULL;
    const char *mode = "$7A000101";
    char buf[128];

    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 39);
    if (!IntuitionBase || !GfxBase)
        return 20;
    rd = ReadArgs("MODEID/K", args, NULL);
    if (args[0])
        mode = (const char *)args[0];
    s = OpenScreenTags(NULL, SA_DisplayID, strtoul(mode + (*mode == '$'), NULL, 16), SA_Depth, 8,
                       SA_Title, (ULONG)"glpresent", SA_ShowTitle, FALSE, SA_Quiet, TRUE, TAG_DONE);
    if (!s) {
        printf("glpresent: no screen in %s\n", mode);
        if (rd) FreeArgs(rd);
        return 10;
    }
    if (rd) FreeArgs(rd);
    if (!(P96Base = OpenLibrary("Picasso96API.library", 2))) {
        printf("glpresent: no Picasso96API.library\n");
        CloseScreen(s);
        return 10;
    } else {
        struct BitMap *bm = s->RastPort.BitMap;
        struct RastPort *rp = &s->RastPort;
        struct P96RenderInfo ri, ri2;
        ULONG fmt = p96GetBitMapAttr(bm, P96BMA_RGBFORMAT), base = p96GetBitMapAttr(bm, P96BMA_BOARDMEMBASE);
        ULONG w = p96GetBitMapAttr(bm, P96BMA_WIDTH);
        LONG lk, lk2;
        UBYTE p1[4], p2[4], p3[4];

        mem = (UBYTE *)p96GetBitMapAttr(bm, P96BMA_MEMORY);
        bpr = p96GetBitMapAttr(bm, P96BMA_BYTESPERROW);
        bpp = p96GetBitMapAttr(bm, P96BMA_BYTESPERPIXEL);
        printf("glpresent: %s, %lux%lu, %ld-bit, RGBFormat %lu, memory $%08lx, board memory $%08lx, %ld bytes a row\n",
               mode, (unsigned long)w, (unsigned long)p96GetBitMapAttr(bm, P96BMA_HEIGHT),
               (long)GetBitMapAttr(bm, BMA_DEPTH), (unsigned long)fmt, (unsigned long)mem,
               (unsigned long)base, (long)bpr);

        /* what MiniGL decides its fast path on */
        check("the screen's bitmap is a Picasso96 one", p96GetBitMapAttr(bm, P96BMA_ISP96) != 0);
        check("it is on the board", p96GetBitMapAttr(bm, P96BMA_ISONBOARD) != 0);
        sprintf(buf, "its memory lies in the board's ($%08lx >= $%08lx)", (unsigned long)mem, (unsigned long)base);
        check(buf, mem && base && (ULONG)mem >= base);
        sprintf(buf, "RGBFormat %lu fits %ld bytes a pixel", (unsigned long)fmt, (long)bpp);
        check(buf, format_fits(fmt, bpp));
        check("a row holds the width", bpr >= (LONG)w * bpp);
        if (!mem || bpp < 1 || bpp > 4 || bpr < 200 * bpp) {
            printf("glpresent: no pixels to test\n");
            goto done;
        }

        /* the lock: the same address, pitch and format, held across a second lock */
        memset(&ri, 0, sizeof(ri));
        memset(&ri2, 0, sizeof(ri2));
        lk = p96LockBitMap(bm, (UBYTE *)&ri, sizeof(ri));
        check("p96LockBitMap gives a handle", lk != 0);
        check("the lock's memory is the bitmap's", ri.Memory == mem);
        check("the lock's bytes a row are the bitmap's", ri.BytesPerRow == bpr);
        check("the lock's RGBFormat is the bitmap's", ri.RGBFormat == fmt);
        lk2 = p96LockBitMap(bm, (UBYTE *)&ri2, sizeof(ri2));
        check("a second lock gives the same memory", lk2 != 0 && ri2.Memory == mem);
        if (lk2) p96UnlockBitMap(bm, lk2);
        if (lk) p96UnlockBitMap(bm, lk);

        /* three pens as graphics.library writes them: the bytes to play the card with */
        SetDrMd(rp, JAM1);
        SetAPen(rp, 1); RectFill(rp, 10, 10, 10 + RW - 1, 10 + RH - 1);
        SetAPen(rp, 2); RectFill(rp, 10, 30, 10 + RW - 1, 30 + RH - 1);
        SetAPen(rp, 3); RectFill(rp, 10, 50, 10 + RW - 1, 50 + RH - 1);
        WaitBlit();
        lk = p96LockBitMap(bm, (UBYTE *)&ri, sizeof(ri));
        memcpy(p1, (const void *)at(10, 10), bpp);
        memcpy(p2, (const void *)at(10, 30), bpp);
        memcpy(p3, (const void *)at(10, 50), bpp);
        check("a RectFill shows up whole at the locked address", holds(10, 10, p1) && holds(10, 30, p2) && holds(10, 50, p3));
        check("two pens give different bytes", memcmp(p1, p2, bpp) != 0 && memcmp(p2, p3, bpp) != 0);

        /* a frame written into the locked bitmap (MiniGL's direct present) */
        put(60, 10, p2);
        if (lk) p96UnlockBitMap(bm, lk);
        if (bpp == 1)
            check("written while locked: ReadPixel sees it", ReadPixel(rp, 70, 12) == 2);
        ClipBlit(rp, 60, 10, rp, 100, 10, RW, RH, 0xc0);
        WaitBlit();
        lk = p96LockBitMap(bm, (UBYTE *)&ri, sizeof(ri));
        check("written while locked: a ClipBlit copies it", holds(100, 10, p2));
        if (lk) p96UnlockBitMap(bm, lk);

        /* written just after the unlock (the newer firmware's async present) */
        lk = p96LockBitMap(bm, (UBYTE *)&ri, sizeof(ri));
        if (lk) p96UnlockBitMap(bm, lk);
        put(60, 30, p3);
        if (bpp == 1)
            check("written after the unlock: ReadPixel sees it", ReadPixel(rp, 70, 32) == 3);
        ClipBlit(rp, 60, 30, rp, 100, 30, RW, RH, 0xc0);
        WaitBlit();
        lk = p96LockBitMap(bm, (UBYTE *)&ri, sizeof(ri));
        check("written after the unlock: a ClipBlit copies it", holds(100, 30, p3));
        if (lk) p96UnlockBitMap(bm, lk);

        /* drawing elsewhere leaves the written frame alone (no stale copy put back) */
        SetAPen(rp, 1); RectFill(rp, 150, 10, 150 + RW - 1, 60);
        ScrollRaster(rp, 0, 4, 150, 10, 150 + RW - 1, 60);
        WaitBlit();
        lk = p96LockBitMap(bm, (UBYTE *)&ri, sizeof(ri));
        check("drawing elsewhere leaves both written frames alone", holds(60, 10, p2) && holds(60, 30, p3));
        if (lk) p96UnlockBitMap(bm, lk);
    done:
        printf("glpresent: %d of %d checks failed\n", failed, checks);
        CloseLibrary(P96Base);
    }
    CloseScreen(s);
    CloseLibrary((struct Library *)GfxBase);
    CloseLibrary((struct Library *)IntuitionBase);
    return failed ? 5 : 0;
}
