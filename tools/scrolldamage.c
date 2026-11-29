/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * scrolldamage [MODEID=$7A000101] : ScrollRaster in a simple-refresh window
 * that another window partly covers (issue #44). What was under the other
 * window has no pixels to scroll into view: graphics.library puts those
 * places on the layer's damage list and sets LAYERREFRESH, and the program
 * redraws them. Without that they stay empty (a console's text scrolled out
 * from under a window on top of it left a hole).
 *
 * Opens a 300x150 borderless simple-refresh window and an 80x40 one on top
 * of it at 100,60, on the Workbench screen or on a screen of its own in
 * MODEID, scrolls the lower window four ways and compares the damage list,
 * the flag and three pixels with what the ROM gives on a native
 * screen. Prints each check and "scrolldamage: N of M checks failed".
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
#define PEN_FILL 1
#define PEN_BG   2
#define PEN_MARK 3

static int checks, failed;

static void check(const char *what, BOOL ok)
{
    checks++;
    if (!ok)
        failed++;
    printf("  %-4s %s\n", ok ? "ok" : "FAIL", what);
}

/* the window as it is before each scroll: one colour, nothing to refresh */
static void reset(struct Window *w)
{
    if (w->WLayer->Flags & LAYERREFRESH) {
        BeginRefresh(w);
        EndRefresh(w, TRUE);
    }
    SetAPen(w->RPort, PEN_FILL);
    SetBPen(w->RPort, PEN_BG);
    SetDrMd(w->RPort, JAM2);
    RectFill(w->RPort, 0, 0, W1W - 1, W1H - 1);
    /* the 20 rows above the upper window in a colour of their own */
    SetAPen(w->RPort, PEN_MARK);
    RectFill(w->RPort, W2X, W2Y - 20, W2X + W2W - 1, W2Y - 1);
    SetAPen(w->RPort, PEN_FILL);
}

/* scroll, then: the flag, the box round the damage list's rectangles and
 * their area (x0 > x1: none wanted) */
static void scroll(struct Window *w, const char *name, WORD dx, WORD dy,
                   WORD sx0, WORD sy0, WORD sx1, WORD sy1,
                   WORD x0, WORD y0, WORD x1, WORD y1, LONG pixels)
{
    struct Layer *L = w->WLayer;
    struct Region *d;
    struct RegionRectangle *rr;
    char buf[96];
    BOOL want = x0 <= x1, flag, bounds = FALSE;
    LONG area = 0;
    WORD bx0 = 32767, by0 = 32767, bx1 = -32768, by1 = -32768;

    reset(w);
    ScrollRaster(w->RPort, dx, dy, sx0, sy0, sx1, sy1);
    LockLayerRom(L);
    flag = (L->Flags & LAYERREFRESH) != 0;
    d = L->DamageList;
    printf("%s: dx %d dy %d of %d,%d-%d,%d: LAYERREFRESH %s", name, dx, dy, sx0, sy0, sx1, sy1,
           flag ? "set" : "clear");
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

static void pixel(struct Window *w, const char *what, WORD x, WORD y, LONG pen)
{
    char buf[96];
    LONG got = ReadPixel(w->RPort, x, y);
    sprintf(buf, "%s: pen %ld at %d,%d (got %ld)", what, (long)pen, x, y, (long)got);
    check(buf, got == pen);
}

int main(void)
{
    LONG args[1] = { 0 };
    struct RDArgs *rd;
    struct Screen *own = NULL, *scr;
    struct Window *w1 = NULL, *w2 = NULL;

    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 39);
    if (!IntuitionBase || !GfxBase)
        return 20;
    rd = ReadArgs("MODEID/K", args, NULL);
    if (args[0]) {
        char *a = (char *)args[0];
        own = OpenScreenTags(NULL, SA_DisplayID, strtoul(a + (*a == '$'), NULL, 16), SA_Depth, 8,
                             SA_Title, (ULONG)"scrolldamage", SA_ShowTitle, FALSE, TAG_DONE);
        if (!own) {
            printf("scrolldamage: no screen in %s\n", a);
            if (rd) FreeArgs(rd);
            return 10;
        }
        scr = own;
    } else
        scr = LockPubScreen(NULL);
    if (rd) FreeArgs(rd);

    if (scr) {
        w1 = OpenWindowTags(NULL, WA_Left, 10, WA_Top, 20, WA_Width, W1W, WA_Height, W1H,
                            WA_Borderless, TRUE, WA_SimpleRefresh, TRUE, WA_RMBTrap, TRUE,
                            own ? WA_CustomScreen : WA_PubScreen, (ULONG)scr, TAG_DONE);
        if (w1)
            w2 = OpenWindowTags(NULL, WA_Left, 10 + W2X, WA_Top, 20 + W2Y, WA_Width, W2W, WA_Height, W2H,
                                WA_Borderless, TRUE, WA_SimpleRefresh, TRUE, WA_RMBTrap, TRUE,
                                own ? WA_CustomScreen : WA_PubScreen, (ULONG)scr, TAG_DONE);
    }
    if (!w2) {
        printf("scrolldamage: no windows\n");
    } else {
        printf("scrolldamage: %dx%d window, %dx%d on top of it at %d,%d, %ld-bit screen\n",
               W1W, W1H, W2W, W2H, W2X, W2Y, (long)GetBitMapAttr(scr->RastPort.BitMap, BMA_DEPTH));
        /* up 20 rows: the 20 rows above the upper window come from under it */
        scroll(w1, "up", 0, 20, 0, 0, W1W - 1, W1H - 1, W2X, W2Y - 20, W2X + W2W - 1, W2Y - 1, 20L * W2W);
        pixel(w1, "moved rows keep their colour", 10, 30, PEN_FILL);
        pixel(w1, "the rows scrolled in are the background", 10, W1H - 5, PEN_BG);
        pixel(w1, "the damage is left as it was", 140, W2Y - 10, PEN_MARK);
        /* left 15 columns */
        scroll(w1, "left", 15, 0, 0, 0, W1W - 1, W1H - 1, W2X - 15, W2Y, W2X - 1, W2Y + W2H - 1, 15L * W2H);
        /* right and down: an L round the upper window's right and bottom */
        scroll(w1, "right+down", -15, -20, 0, 0, W1W - 1, W1H - 1,
               W2X + 15, W2Y + 20, W2X + W2W + 14, W2Y + W2H + 19,
               15L * 20 + 20L * W2W);
        /* a rectangle that does not reach the upper window */
        scroll(w1, "clear of it", 0, 20, 0, 0, W2X - 10, W1H - 1, 1, 1, 0, 0, 0);
        printf("scrolldamage: %d of %d checks failed\n", failed, checks);
    }
    if (w2) CloseWindow(w2);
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
