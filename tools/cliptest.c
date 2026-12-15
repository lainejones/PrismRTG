/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * cliptest [MODEID=$7A000001] : drawing into a window whose layer has a
 * clip region installed (InstallClipRegion) stays inside the region.
 *
 * Programs that draw lists (Directory Opus 5 listers) install a region
 * over the list area and draw whole lines of text into it; what falls
 * outside must not reach the screen. Each drawing call is made across the
 * region's edges, plain and with a second window on top (more than one
 * ClipRect); every pixel outside the region has to keep the background and
 * at least one inside has to change. Prints each call that drew outside
 * and "cliptest: N of M checks failed".
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <graphics/gfx.h>
#include <graphics/gfxmacros.h>
#include <graphics/rastport.h>
#include <graphics/regions.h>
#include <graphics/text.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/layers.h>
#include <proto/dos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct IntuitionBase *IntuitionBase;
struct GfxBase *GfxBase;
struct Library *LayersBase;

#define WW 300
#define WH 150
/* the region, in window coordinates */
#define RX0 40
#define RY0 30
#define RX1 199
#define RY1 89

static struct Window *w;
static struct RastPort *rp;
static LONG bad, done;
static UBYTE chunky[64 * 16];
#define STRIDE ((WW + 15) & ~15)            /* ReadPixelArray8 rows are a multiple of 16 wide */
static UBYTE seen[STRIDE * WH];
static struct RastPort trp;                 /* its one-row bitmap is made in main */
static UWORD tmpl[16 * 4];

static void back(void)
{
    struct Region *old = InstallClipRegion(w->WLayer, NULL);
    SetDrMd(rp, JAM1);
    SetAPen(rp, 1);
    RectFill(rp, 0, 0, WW - 1, WH - 1);
    InstallClipRegion(w->WLayer, old);
    SetAPen(rp, 2);
    SetBPen(rp, 3);
}

static void check(const char *what)
{
    struct Region *old;
    LONG x, y, out = 0, in = 0, fx = 0, fy = 0;
    WaitBlit();
    old = InstallClipRegion(w->WLayer, NULL);
    /* whole rows at a time: a pixel at a time takes minutes on a 68030 */
    ReadPixelArray8(rp, 0, 0, WW - 1, WH - 1, seen, &trp);
    for (y = 0; y < WH; y++)
        for (x = 0; x < WW; x++) {
            LONG c = seen[y * STRIDE + x];
            if (x >= RX0 && x <= RX1 && y >= RY0 && y <= RY1)
                in += c != 1;
            else if (c != 1 && !out++) { fx = x; fy = y; }
        }
    InstallClipRegion(w->WLayer, old);
    done++;
    if (out || !in) {
        bad++;
        printf("%s: %ld pixels outside the region (first at %ld,%ld), %ld inside\n", what, (long)out,
               (long)fx, (long)fy, (long)in);
    }
}

static void all(const char *tag)
{
    static const char line[] = "Disk.info   1056 14-Mar-26 23:38:28 ----rwed comment";
    char name[64];
    struct BitMap *bm;
    WORD i;

#define T(n) (sprintf(name, "%s %s", tag, n), name)
    for (i = 0; i < 4; i++) {
        back();
        SetDrMd(rp, (i & 1) ? JAM2 : JAM1);
        SetSoftStyle(rp, (i & 2) ? FSF_BOLD : 0, FSF_BOLD | FSF_ITALIC | FSF_UNDERLINED);
        Move(rp, RX0 - 20, RY0 + 20 + rp->TxBaseline);
        Text(rp, line, sizeof(line) - 1);
        Move(rp, RX0 + 10, RY1 - 3);                /* across the bottom edge */
        Text(rp, line, sizeof(line) - 1);
        Move(rp, RX0 + 10, RY0 + 2);                /* across the top edge */
        Text(rp, line, 10);
        check(T(i == 0 ? "Text JAM1" : i == 1 ? "Text JAM2" : i == 2 ? "Text bold JAM1" : "Text bold JAM2"));
    }
    SetSoftStyle(rp, 0, FSF_BOLD | FSF_ITALIC | FSF_UNDERLINED);
    SetDrMd(rp, JAM1);

    back(); RectFill(rp, 10, 10, WW - 10, WH - 10); check(T("RectFill"));
    back(); SetDrMd(rp, COMPLEMENT); RectFill(rp, 10, 10, WW - 10, WH - 10); SetDrMd(rp, JAM1); check(T("RectFill COMPLEMENT"));
    {
        static UWORD ptn[2] = { 0xaaaa, 0x5555 };
        back(); SetDrMd(rp, JAM2); SetAfPt(rp, ptn, 1); RectFill(rp, 10, 10, WW - 10, WH - 10);
        SetAfPt(rp, NULL, 0); SetDrMd(rp, JAM1); check(T("RectFill pattern"));
    }
    back(); EraseRect(rp, 10, 10, WW - 10, WH - 10); check(T("EraseRect"));
    back(); Move(rp, 5, 5); Draw(rp, WW - 5, WH - 5); Move(rp, 5, 60); Draw(rp, WW - 5, 60);
    Move(rp, 100, 5); Draw(rp, 100, WH - 5); check(T("Draw"));
    back(); DrawEllipse(rp, 120, 60, 110, 50); DrawEllipse(rp, 120, 60, 60, 20); check(T("DrawEllipse"));
    back(); for (i = 0; i < WW - 4; i++) WritePixel(rp, i, 20 + i / 3); check(T("WritePixel"));
    back(); BltTemplate((PLANEPTR)tmpl, 0, 8, rp, RX0 - 30, RY0 - 8, 64, 16);
    BltTemplate((PLANEPTR)tmpl, 3, 8, rp, RX1 - 20, RY1 - 8, 50, 16); check(T("BltTemplate"));
    back(); ScrollRaster(rp, 7, 5, 10, 10, WW - 10, WH - 10); check(T("ScrollRaster"));
    back(); ClipBlit(rp, 0, 0, rp, 30, 20, 0, 0, 0xc0);                 /* nothing to copy: must be a no-op */
    BltBitMapRastPort(rp->BitMap, 0, 0, rp, RX0 - 20, RY0 - 10, 100, 40, 0x30); check(T("BltBitMapRastPort"));
    if ((bm = AllocBitMap(64, 16, 8, BMF_CLEAR, rp->BitMap))) {
        struct RastPort t;
        InitRastPort(&t);
        t.BitMap = bm;
        SetAPen(&t, 2);
        RectFill(&t, 0, 0, 63, 15);
        back(); BltBitMapRastPort(bm, 0, 0, rp, RX0 - 30, RY0 - 8, 64, 16, 0xc0);
        BltBitMapRastPort(bm, 0, 0, rp, RX1 - 20, RY1 - 8, 64, 16, 0xc0); check(T("BltBitMapRastPort friend"));
        back(); BltMaskBitMapRastPort(bm, 0, 0, rp, RX1 - 20, RY0 - 8, 64, 16, 0xe0, (PLANEPTR)tmpl);
        check(T("BltMaskBitMapRastPort"));
        WaitBlit();
        FreeBitMap(bm);
    }
    back(); WriteChunkyPixels(rp, RX0 - 30, RY0 - 8, RX0 + 33, RY0 + 7, chunky, 64);
    WriteChunkyPixels(rp, RX1 - 20, RY1 - 8, RX1 + 43, RY1 + 7, chunky, 64); check(T("WriteChunkyPixels"));
    {
        static struct RastPort trp;
        struct BitMap *tb = AllocBitMap(64, 1, 8, 0, NULL);
        if (tb) {
            InitRastPort(&trp);
            trp.BitMap = tb;
            back(); WritePixelArray8(rp, RX0 - 30, RY0 - 8, RX0 + 33, RY0 + 7, chunky, &trp);
            memset(chunky, 2, sizeof(chunky));
            WritePixelArray8(rp, RX1 - 20, RY1 - 8, RX1 + 43, RY1 + 7, chunky, &trp);
            memset(chunky, 2, sizeof(chunky));
            check(T("WritePixelArray8"));
            FreeBitMap(tb);
        }
    }
    {
        static UBYTE abuf[5 * 8];
        static struct AreaInfo ai;
        static struct TmpRas tr;
        PLANEPTR r = AllocRaster(WW, WH);
        if (r) {
            InitArea(&ai, abuf, 8); InitTmpRas(&tr, r, RASSIZE(WW, WH));
            rp->AreaInfo = &ai; rp->TmpRas = &tr;
            back(); AreaMove(rp, 10, 10); AreaDraw(rp, WW - 10, 40); AreaDraw(rp, 60, WH - 10); AreaEnd(rp);
            check(T("AreaEnd"));
            WaitBlit();
            rp->AreaInfo = NULL; rp->TmpRas = NULL;
            FreeRaster(r, WW, WH);
        }
    }
#undef T
}

int main(void)
{
    LONG args[1] = { 0 };
    struct RDArgs *rd;
    struct Screen *scr = NULL;
    struct Window *top = NULL;
    struct Region *rg = NULL, *old;
    struct Rectangle r = { RX0, RY0, RX1, RY1 };
    const char *a;
    LONG i;

    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 39);
    LayersBase = OpenLibrary("layers.library", 39);
    if (!IntuitionBase || !GfxBase || !LayersBase)
        return 20;
    rd = ReadArgs("MODEID/K", args, NULL);
    a = args[0] ? (const char *)args[0] : "$7A000001";
    scr = OpenScreenTags(NULL, SA_DisplayID, strtoul(a + (*a == '$'), NULL, 16), SA_Depth, 8,
                         SA_Title, (ULONG)"cliptest", SA_ShowTitle, FALSE, TAG_DONE);
    if (!scr) {
        printf("cliptest: no screen in %s\n", a);
        if (rd) FreeArgs(rd);
        return 10;
    }
    if (rd) FreeArgs(rd);
    for (i = 0; i < 256; i++)       /* told apart at 15 bits too */
        SetRGB32(&scr->ViewPort, i, (ULONG)(i & 7) << 29, (ULONG)((i >> 3) & 7) << 29, (ULONG)(i >> 6) << 30);
    memset(chunky, 2, sizeof(chunky));
    for (i = 0; i < 64; i++)
        tmpl[i] = (i & 1) ? 0xf0f0 : 0xffff;

    w = OpenWindowTags(NULL, WA_Left, 40, WA_Top, 40, WA_Width, WW, WA_Height, WH, WA_Borderless, TRUE,
                       WA_RMBTrap, TRUE, WA_SimpleRefresh, TRUE, WA_CustomScreen, (ULONG)scr, TAG_DONE);
    rg = NewRegion();
    InitRastPort(&trp);
    trp.BitMap = AllocBitMap(STRIDE, 1, 8, 0, NULL);
    if (!w || !rg || !trp.BitMap || !OrRectRegion(rg, &r))
        printf("cliptest: no window or no memory\n");
    else {
        rp = w->RPort;
        old = InstallClipRegion(w->WLayer, rg);
        all("one piece:");
        /* a window over the middle of the region: the layer is several ClipRects */
        top = OpenWindowTags(NULL, WA_Left, 40 + 100, WA_Top, 40 + 50, WA_Width, 40, WA_Height, 20,
                             WA_Borderless, TRUE, WA_RMBTrap, TRUE, WA_CustomScreen, (ULONG)scr, TAG_DONE);
        if (top) {
            WindowToFront(top);
            Delay(10);
            InstallClipRegion(w->WLayer, NULL);         /* layers rebuilt the list: install again */
            InstallClipRegion(w->WLayer, rg);
            all("with a window on top:");
        }
        InstallClipRegion(w->WLayer, old);
        printf("cliptest: %ld of %ld checks failed\n", (long)bad, (long)done);
    }
    if (top) CloseWindow(top);
    if (w) CloseWindow(w);
    if (rg) DisposeRegion(rg);
    if (trp.BitMap) FreeBitMap(trp.BitMap);
    CloseScreen(scr);
    CloseLibrary(LayersBase);
    CloseLibrary((struct Library *)GfxBase);
    CloseLibrary((struct Library *)IntuitionBase);
    return bad ? 5 : 0;
}
