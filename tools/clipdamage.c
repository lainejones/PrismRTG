/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * clipdamage [MODEID=$7A000101] : ClipBlit out of a simple-refresh window
 * that another window partly covers. The covered part of the source has no
 * pixels: graphics.library leaves the places it would land on as they are.
 * Unlike ScrollRaster (see scrolldamage) it puts nothing on a damage list
 * and does not set LAYERREFRESH, whatever the destination is.
 *
 * Opens a 300x150 borderless simple-refresh window with an 80x40 one on top
 * of it at 100,60, and a second 120x70 simple-refresh window below, on the
 * Workbench screen or on a screen of its own in MODEID. Copies a rectangle
 * that holds the covered part to four places and compares the pixels, the
 * damage list and the flag with what the ROM gives on a native screen. Prints
 * each check and "clipdamage: N of M checks failed".
 */
#include <exec/types.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <graphics/gfx.h>
#include <graphics/layers.h>
#include <graphics/clip.h>
#include <graphics/regions.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/dos.h>
#include <stdio.h>
#include <stdlib.h>

struct IntuitionBase *IntuitionBase;
struct GfxBase *GfxBase;

#define W1W 300
#define W1H 150
#define W2X 100
#define W2Y 60
#define W2W 80
#define W2H 40
#define W3W 120
#define W3H 70
#define PEN_FILL 1
#define PEN_BG   2
#define PEN_MARK 3

/* the source rectangle: the covered part with 10 pixels round it */
#define SX (W2X - 10)
#define SY (W2Y - 10)
#define SW (W2W + 20)
#define SH (W2H + 20)

static int checks, failed;

static void check(const char *what, BOOL ok)
{
    checks++;
    if (!ok)
        failed++;
    printf("  %-4s %s\n", ok ? "ok" : "FAIL", what);
}

/* a window as it is before each copy: one colour, nothing to refresh */
static void reset(struct Window *w, UBYTE pen)
{
    if (w->WLayer->Flags & LAYERREFRESH) {
        BeginRefresh(w);
        EndRefresh(w, TRUE);
    }
    SetAPen(w->RPort, pen);
    SetBPen(w->RPort, PEN_BG);
    SetDrMd(w->RPort, JAM2);
    RectFill(w->RPort, 0, 0, w->Width - 1, w->Height - 1);
}

/* after a copy: the flag, the box round the damage list's rectangles and
 * their area (x0 > x1: none wanted) */
static void damage(struct Window *w, const char *name, WORD x0, WORD y0, WORD x1, WORD y1, LONG pixels)
{
    struct Layer *L = w->WLayer;
    struct Region *d;
    struct RegionRectangle *rr;
    char buf[96];
    BOOL want = x0 <= x1, flag, bounds = FALSE;
    LONG area = 0;
    WORD bx0 = 32767, by0 = 32767, bx1 = -32768, by1 = -32768;

    LockLayerRom(L);
    flag = (L->Flags & LAYERREFRESH) != 0;
    d = L->DamageList;
    printf("%s: LAYERREFRESH %s", name, flag ? "set" : "clear");
    if (d && d->RegionRectangle) {
        printf(", damage");
        for (rr = d->RegionRectangle; rr; rr = rr->Next) {
            WORD rx0 = d->bounds.MinX + rr->bounds.MinX, ry0 = d->bounds.MinY + rr->bounds.MinY;
            WORD rx1 = d->bounds.MinX + rr->bounds.MaxX, ry1 = d->bounds.MinY + rr->bounds.MaxY;
            printf(" [%d,%d-%d,%d]", rx0, ry0, rx1, ry1);
            area += (LONG)(rx1 - rx0 + 1) * (ry1 - ry0 + 1);
            if (rx0 < bx0) bx0 = rx0;
            if (ry0 < by0) by0 = ry0;
            if (rx1 > bx1) bx1 = rx1;
            if (ry1 > by1) by1 = ry1;
        }
        bounds = bx0 == x0 && by0 == y0 && bx1 == x1 && by1 == y1 && area == pixels;
        printf(" (%ld pixels)\n", (long)area);
    } else
        printf(", no damage\n");
    UnlockLayerRom(L);
    if (want) {
        check("LAYERREFRESH is set", flag);
        sprintf(buf, "the damage is %ld pixels in %d,%d-%d,%d", (long)pixels, x0, y0, x1, y1);
        check(buf, bounds);
    } else {
        check("LAYERREFRESH stays clear", !flag);
        check("no damage", !(d && d->RegionRectangle));
    }
}

static void pixel(struct RastPort *rp, const char *what, WORD x, WORD y, LONG pen)
{
    char buf[96];
    LONG got = ReadPixel(rp, x, y);
    sprintf(buf, "%s: pen %ld at %d,%d (got %ld)", what, (long)pen, x, y, (long)got);
    check(buf, got == pen);
}

int main(void)
{
    LONG args[1] = { 0 };
    struct RDArgs *rd;
    struct Screen *own = NULL, *scr;
    struct Window *w1 = NULL, *w2 = NULL, *w3 = NULL;
    struct BitMap *bm;
    struct RastPort brp;

    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 39);
    if (!IntuitionBase || !GfxBase)
        return 20;
    rd = ReadArgs("MODEID/K", args, NULL);
    if (args[0]) {
        char *a = (char *)args[0];
        own = OpenScreenTags(NULL, SA_DisplayID, strtoul(a + (*a == '$'), NULL, 16), SA_Depth, 8,
                             SA_Title, (ULONG)"clipdamage", SA_ShowTitle, FALSE, TAG_DONE);
        if (!own) {
            printf("clipdamage: no screen in %s\n", a);
            if (rd) FreeArgs(rd);
            return 10;
        }
        scr = own;
    } else
        scr = LockPubScreen(NULL);
    if (rd) FreeArgs(rd);

    if (scr) {
        w1 = OpenWindowTags(NULL, WA_Left, 10, WA_Top, 12, WA_Width, W1W, WA_Height, W1H,
                            WA_Borderless, TRUE, WA_SimpleRefresh, TRUE, WA_RMBTrap, TRUE,
                            own ? WA_CustomScreen : WA_PubScreen, (ULONG)scr, TAG_DONE);
        if (w1)
            w3 = OpenWindowTags(NULL, WA_Left, 10, WA_Top, 12 + W1H + 4, WA_Width, W3W, WA_Height, W3H,
                                WA_Borderless, TRUE, WA_SimpleRefresh, TRUE, WA_RMBTrap, TRUE,
                                own ? WA_CustomScreen : WA_PubScreen, (ULONG)scr, TAG_DONE);
        if (w3)
            w2 = OpenWindowTags(NULL, WA_Left, 10 + W2X, WA_Top, 12 + W2Y, WA_Width, W2W, WA_Height, W2H,
                                WA_Borderless, TRUE, WA_SimpleRefresh, TRUE, WA_RMBTrap, TRUE,
                                own ? WA_CustomScreen : WA_PubScreen, (ULONG)scr, TAG_DONE);
    }
    if (!w2) {
        printf("clipdamage: no windows\n");
    } else {
        struct RastPort *rp = w1->RPort;

        printf("clipdamage: %dx%d window, %dx%d on top of it at %d,%d, a %dx%d window below, %ld-bit screen\n",
               W1W, W1H, W2W, W2H, W2X, W2Y, W3W, W3H, (long)GetBitMapAttr(scr->RastPort.BitMap, BMA_DEPTH));

        /* inside the window, to a place clear of the upper window */
        reset(w1, PEN_FILL);
        SetAPen(rp, PEN_MARK);
        RectFill(rp, 195, 85, 195 + SW - 1, 85 + SH - 1);
        ClipBlit(rp, SX, SY, rp, 195, 85, SW, SH, 0xc0);
        damage(w1, "same window", 1, 1, 0, 0, 0);
        pixel(rp, "the visible part is copied", 198, 88, PEN_FILL);
        pixel(rp, "the covered part is left as it was", 240, 110, PEN_MARK);

        /* inside the window, to a place the upper window partly covers */
        reset(w1, PEN_FILL);
        SetAPen(rp, PEN_MARK);
        RectFill(rp, 60, 40, 60 + SW - 1, 40 + SH - 1);
        ClipBlit(rp, SX, SY, rp, 60, 40, SW, SH, 0xc0);
        damage(w1, "same window, covered destination", 1, 1, 0, 0, 0);
        /* from 185,53, outside the marked rectangle */
        pixel(rp, "the visible part is copied", 155, 43, PEN_FILL);
        pixel(rp, "the covered part is left as it was", 80, 55, PEN_MARK);

        /* into the other simple-refresh window */
        reset(w1, PEN_FILL);
        reset(w3, PEN_MARK);
        ClipBlit(rp, SX, SY, w3->RPort, 5, 5, SW, SH, 0xc0);
        damage(w3, "other window", 1, 1, 0, 0, 0);
        damage(w1, "other window, the source", 1, 1, 0, 0, 0);
        pixel(w3->RPort, "the visible part is copied", 8, 8, PEN_FILL);
        pixel(w3->RPort, "the covered part is left as it was", 50, 30, PEN_MARK);

        /* a rectangle with nothing covered */
        reset(w1, PEN_FILL);
        ClipBlit(rp, 0, 0, rp, 200, 100, 80, 40, 0xc0);
        damage(w1, "nothing covered", 1, 1, 0, 0, 0);

        /* into a bitmap without a layer: the covered part is left alone */
        if ((bm = AllocBitMap(SW, SH, 2, BMF_CLEAR, NULL))) {
            InitRastPort(&brp);
            brp.BitMap = bm;
            SetRast(&brp, PEN_MARK);
            reset(w1, PEN_FILL);
            ClipBlit(rp, SX, SY, &brp, 0, 0, SW, SH, 0xc0);
            printf("bitmap without a layer:\n");
            pixel(&brp, "the visible part is copied", 3, 3, PEN_FILL);
            pixel(&brp, "the covered part is left as it was", 50, 30, PEN_MARK);
            damage(w1, "bitmap, the source", 1, 1, 0, 0, 0);
            FreeBitMap(bm);
        }
        printf("clipdamage: %d of %d checks failed\n", failed, checks);
    }
    if (w2) CloseWindow(w2);
    if (w3) {
        if (w3->WLayer->Flags & LAYERREFRESH) {
            BeginRefresh(w3);
            EndRefresh(w3, TRUE);
        }
        CloseWindow(w3);
    }
    if (w1) {
        if (w1->WLayer->Flags & LAYERREFRESH) {
            BeginRefresh(w1);
            EndRefresh(w1, TRUE);
        }
        CloseWindow(w1);
    }
    if (own) CloseScreen(own);
    else if (scr) UnlockPubScreen(NULL, scr);
    CloseLibrary((struct Library *)GfxBase);
    CloseLibrary((struct Library *)IntuitionBase);
    return failed ? 5 : 0;
}
