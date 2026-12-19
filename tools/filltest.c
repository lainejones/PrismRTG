/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/* filltest: cybergraphics FillPixelArray, on the screen and on an off-screen
 * friend bitmap, at every size and alignment that takes a different path -
 * a few pixels (the CPU), odd and even start and width (16-bit pairs),
 * wide and tall (the card's fill) - each read back on all four edges and one
 * pixel outside. Prints the failures and "N checks, M failed".
 *
 *   filltest [MODEID=$7a000102]
 *
 * MUI 5 paints its window backgrounds with FillPixelArray; this guards the
 * card-fill path added for it (2026-12-17). On an 8-bit screen the colours
 * are the nearest pens, so only "inside differs from outside" is checked. */
#include <exec/types.h>
#include <dos/dos.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <intuition/screens.h>
#include <cybergraphx/cybergraphics.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/cybergraphics.h>
#include <stdio.h>
#include <stdlib.h>

struct Library *CyberGfxBase;
static int fails, checks, deep;
static ULONG tol;

static BOOL same(ULONG p, ULONG c)
{
    int i;
    for (i = 0; i < 24; i += 8) {
        LONG d = (LONG)((p >> i) & 255) - (LONG)((c >> i) & 255);
        if (d < 0) d = -d;
        if ((ULONG)d > tol) return FALSE;
    }
    return TRUE;
}

/* fill x,y,w,h with c over a background bg, then check the edges inside and
 * the ring of pixels just outside */
static void one(struct RastPort *rp, const char *where, WORD x, WORD y, WORD w, WORD h,
                ULONG c, ULONG bg, WORD W, WORD H)
{
    WORD i, bad = 0;
    ULONG inside, outside;
    FillPixelArray(rp, 0, 0, W, H, bg);
    FillPixelArray(rp, x, y, w, h, c);
    {
        WORD ox = x > 0 ? x - 1 : x + w, oy = y;
        if (ox >= W) { ox = x; oy = y > 0 ? y - 1 : y + h; }
        inside = ReadRGBPixel(rp, x, y);
        outside = oy < H ? ReadRGBPixel(rp, ox, oy) : ~inside;   /* the fill covers everything */
    }
#define IN(px, py)  do { ULONG v = ReadRGBPixel(rp, px, py); \
        if (deep ? !same(v, c) : v != inside) bad++; } while (0)
#define OUT(px, py) do { if ((px) >= 0 && (py) >= 0 && (px) < W && (py) < H) { \
        ULONG v = ReadRGBPixel(rp, px, py); if (deep ? !same(v, bg) : v != outside) bad++; } } while (0)
    for (i = 0; i < w; i++) { IN(x + i, y); IN(x + i, y + h - 1); OUT(x + i, y - 1); OUT(x + i, y + h); }
    for (i = 0; i < h; i++) { IN(x, y + i); IN(x + w - 1, y + i); OUT(x - 1, y + i); OUT(x + w, y + i); }
    IN(x + w / 2, y + h / 2);
    if (!deep && inside == outside) bad++;
    checks++;
    if (bad) {
        fails++;
        printf("  FAILED %s fill %d,%d %dx%d %06lx: %d pixels wrong\n", where, x, y, w, h,
               (unsigned long)c, bad);
    }
#undef IN
#undef OUT
}

static void run(struct RastPort *rp, const char *where, WORD W, WORD H)
{
    static const WORD xs[] = { 0, 1, 2, 3, 17 };
    static const WORD ws[] = { 1, 2, 3, 4, 5, 11, 12, 13, 64, 65, 255, 256, 257 };
    static const WORD hs[] = { 1, 2, 7, 33 };
    static const ULONG cs[] = { 0xff0000, 0x00ff00, 0x0000ff, 0xffffff, 0x102030, 0x808080 };
    int a, b, d, k = 0;
    for (a = 0; a < (int)(sizeof(xs) / sizeof(xs[0])); a++)
        for (b = 0; b < (int)(sizeof(ws) / sizeof(ws[0])); b++)
            for (d = 0; d < (int)(sizeof(hs) / sizeof(hs[0])); d++, k++)
                if (xs[a] + ws[b] + 1 < W && 5 + hs[d] + 1 < H)
                    one(rp, where, xs[a], 5, ws[b], hs[d], cs[k % 6], cs[(k + 3) % 6] ^ 0x0f0f0f, W, H);
    /* the whole area, and a fill clipped at the right and bottom edges */
    one(rp, where, 0, 0, W, H, 0x336699, 0x000000, W, H);
    one(rp, where, W - 40, H - 20, 40, 20, 0xc0c000, 0x0000c0, W, H);
}

int main(void)
{
    LONG args[1] = { 0 };
    struct RDArgs *ra;
    ULONG id = 0x7a000102;
    struct Screen *scr;
    struct BitMap *bm;
    struct RastPort brp;

    if ((ra = ReadArgs("MODEID/K", args, NULL))) {
        if (args[0]) {
            const char *s = (const char *)args[0];
            id = strtoul(*s == '$' ? s + 1 : s, NULL, 16);
        }
        FreeArgs(ra);
    }
    if (!(CyberGfxBase = OpenLibrary("cybergraphics.library", 40))) {
        printf("filltest: no cybergraphics.library\n");
        return 20;
    }
    if (!(scr = OpenScreenTags(NULL, SA_DisplayID, id, SA_Width, 640, SA_Height, 480,
                               SA_Title, (ULONG)"filltest", SA_ShowTitle, FALSE, SA_Quiet, TRUE, TAG_DONE))) {
        printf("filltest: no screen in mode %08lx\n", (unsigned long)id);
        CloseLibrary(CyberGfxBase);
        return 20;
    }
    deep = GetBitMapAttr(scr->RastPort.BitMap, BMA_DEPTH) > 8;
    tol = deep && GetBitMapAttr(scr->RastPort.BitMap, BMA_DEPTH) <= 16 ? 8 : 0;
    printf("filltest: mode %08lx, %ld bits\n", (unsigned long)id,
           (long)GetBitMapAttr(scr->RastPort.BitMap, BMA_DEPTH));

    run(&scr->RastPort, "screen", 640, 480);
    if ((bm = AllocBitMap(400, 120, GetBitMapAttr(scr->RastPort.BitMap, BMA_DEPTH),
                          BMF_MINPLANES | BMF_DISPLAYABLE, scr->RastPort.BitMap))) {
        InitRastPort(&brp);
        brp.BitMap = bm;
        run(&brp, "bitmap", 400, 120);
        WaitBlit();
        FreeBitMap(bm);
    } else
        printf("  (no off-screen bitmap)\n");

    CloseScreen(scr);
    CloseLibrary(CyberGfxBase);
    printf("filltest: %d checks, %d failed\n", checks, fails);
    return fails ? 10 : 0;
}
