/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * scrollbf [MODEID=$7A000101] : what ScrollRasterBF and ScrollRaster put in
 * the strip that scrolls in (issue #46). ScrollRasterBF clears it as
 * EraseRect does: through the layer's backfill hook when the window has one
 * (Directory Opus 5 paints its lister background that way), not at all with
 * LAYERS_NOBACKFILL, and with pen 0 otherwise. ScrollRaster uses BgPen.
 *
 * Opens 200x100 borderless smart-refresh windows on the Workbench screen or
 * on a screen of its own in MODEID: one with a backfill hook that fills
 * with pen 3 and counts the pixels it is asked for, one with no backfill,
 * one plain; scrolls them and compares pixels and the hook's pixel count
 * with what the ROM gives on a native screen. Prints each check and
 * "scrollbf: N of M checks failed".
 */
#include <exec/types.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <graphics/gfx.h>
#include <graphics/layers.h>
#include <graphics/clip.h>
#include <graphics/rastport.h>
#include <utility/hooks.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/dos.h>
#include <stdio.h>
#include <stdlib.h>

struct IntuitionBase *IntuitionBase;
struct GfxBase *GfxBase;

#define WW 200
#define WH 100
#define PEN_FILL 1
#define PEN_BG   2
#define PEN_HOOK 3

static int checks, failed;
static LONG hookCalls, hookArea;

struct BFMsg { struct Layer *layer; struct Rectangle bounds; LONG ox, oy; };

/* the backfill hook: pen 3 over the rectangle, in the bitmap's own
 * coordinates and without the layer (which is locked) */
static ULONG bf_hook(register struct Hook *h __asm("a0"), register struct RastPort *rp __asm("a2"),
                     register struct BFMsg *m __asm("a1"))
{
    struct RastPort r = *rp;

    r.Layer = NULL;
    SetAPen(&r, PEN_HOOK);
    SetDrMd(&r, JAM1);
    RectFill(&r, m->bounds.MinX, m->bounds.MinY, m->bounds.MaxX, m->bounds.MaxY);
    hookCalls++;
    hookArea += (LONG)(m->bounds.MaxX - m->bounds.MinX + 1) * (m->bounds.MaxY - m->bounds.MinY + 1);
    return 0;
}

static struct Hook bfHook;

static void check(const char *what, BOOL ok)
{
    checks++;
    if (!ok)
        failed++;
    printf("  %-4s %s\n", ok ? "ok" : "FAIL", what);
}

static void pixel(struct RastPort *rp, const char *what, WORD x, WORD y, LONG pen)
{
    char buf[96];
    LONG got = ReadPixel(rp, x, y);
    sprintf(buf, "%s: pen %ld at %d,%d (got %ld)", what, (long)pen, x, y, (long)got);
    check(buf, got == pen);
}

static void area(LONG want)
{
    char buf[96];
    sprintf(buf, "the hook was asked for %ld pixels (got %ld in %ld calls)", (long)want, (long)hookArea,
            (long)hookCalls);
    check(buf, hookArea == want);
}

/* one colour everywhere, BgPen 2, then the scroll */
static void scroll(struct RastPort *rp, const char *name, BOOL bf, WORD dx, WORD dy)
{
    SetAPen(rp, PEN_FILL);
    SetBPen(rp, PEN_BG);
    SetDrMd(rp, JAM2);
    RectFill(rp, 0, 0, WW - 1, WH - 1);
    hookCalls = hookArea = 0;
    printf("%s: %s dx %d dy %d\n", name, bf ? "ScrollRasterBF" : "ScrollRaster", dx, dy);
    if (bf)
        ScrollRasterBF(rp, dx, dy, 0, 0, WW - 1, WH - 1);
    else
        ScrollRaster(rp, dx, dy, 0, 0, WW - 1, WH - 1);
}

static struct Window *open(struct Screen *scr, BOOL own, WORD x, WORD y, WORD w, WORD h, struct Hook *bf)
{
    return OpenWindowTags(NULL, WA_Left, x, WA_Top, y, WA_Width, w, WA_Height, h,
                          WA_Borderless, TRUE, WA_SmartRefresh, TRUE, WA_RMBTrap, TRUE,
                          own ? WA_CustomScreen : WA_PubScreen, (ULONG)scr,
                          bf ? WA_BackFill : TAG_IGNORE, (ULONG)bf, TAG_DONE);
}

int main(void)
{
    LONG args[1] = { 0 };
    struct RDArgs *rd;
    struct Screen *own = NULL, *scr;
    struct Window *w, *top;
    struct BitMap *bm;

    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 39);
    if (!IntuitionBase || !GfxBase)
        return 20;
    rd = ReadArgs("MODEID/K", args, NULL);
    if (args[0]) {
        char *a = (char *)args[0];
        own = OpenScreenTags(NULL, SA_DisplayID, strtoul(a + (*a == '$'), NULL, 16), SA_Depth, 8,
                             SA_Title, (ULONG)"scrollbf", SA_ShowTitle, FALSE, TAG_DONE);
        if (!own) {
            printf("scrollbf: no screen in %s\n", a);
            if (rd) FreeArgs(rd);
            return 10;
        }
        scr = own;
    } else
        scr = LockPubScreen(NULL);
    if (rd) FreeArgs(rd);
    if (!scr)
        return 10;
    bfHook.h_Entry = (ULONG (*)())bf_hook;
    printf("scrollbf: %dx%d windows, %ld-bit screen\n", WW, WH,
           (long)GetBitMapAttr(scr->RastPort.BitMap, BMA_DEPTH));

    /* a window with a backfill hook */
    if ((w = open(scr, own != NULL, 10, 20, WW, WH, &bfHook))) {
        scroll(w->RPort, "hook", TRUE, 0, 20);
        pixel(w->RPort, "moved rows keep their colour", 10, 10, PEN_FILL);
        pixel(w->RPort, "the rows scrolled in are the hook's", 10, WH - 5, PEN_HOOK);
        area(20L * WW);
        scroll(w->RPort, "hook", TRUE, 0, -20);
        pixel(w->RPort, "the rows scrolled in at the top are the hook's", WW - 10, 5, PEN_HOOK);
        pixel(w->RPort, "moved rows keep their colour", 10, WH - 5, PEN_FILL);
        area(20L * WW);
        scroll(w->RPort, "hook", TRUE, 15, 20);
        pixel(w->RPort, "the columns scrolled in are the hook's", WW - 5, 10, PEN_HOOK);
        pixel(w->RPort, "the rows scrolled in are the hook's", 10, WH - 5, PEN_HOOK);
        pixel(w->RPort, "moved pixels keep their colour", 10, 10, PEN_FILL);
        area(20L * WW + 15L * WH);          /* both strips whole: the corner twice */
        scroll(w->RPort, "hook", TRUE, 0, WH + 50);
        pixel(w->RPort, "a scroll by more than the height: all the hook's", WW / 2, WH / 2, PEN_HOOK);
        area((LONG)WW * WH);
        scroll(w->RPort, "hook", FALSE, 0, 20);
        pixel(w->RPort, "ScrollRaster: moved rows keep their colour", 10, 10, PEN_FILL);
        pixel(w->RPort, "ScrollRaster: the rows scrolled in", 10, WH - 5, PEN_BG);
        area(0);
        /* with a window over part of the strip: the hook still gets all of
         * it (the hidden part is in the smart-refresh backing store) */
        if ((top = open(scr, own != NULL, 10 + 60, 20 + 70, 80, 40, NULL))) {
            scroll(w->RPort, "hook, partly covered", TRUE, 0, 20);
            pixel(w->RPort, "moved rows keep their colour", 10, 10, PEN_FILL);
            pixel(w->RPort, "the rows scrolled in are the hook's", 10, WH - 5, PEN_HOOK);
            pixel(w->RPort, "and under the other window", 100, WH - 5, PEN_HOOK);
            pixel(w->RPort, "moved rows under the other window keep their colour", 100, 75, PEN_FILL);
            area(20L * WW);
            CloseWindow(top);
        }
        CloseWindow(w);
    } else
        check("window with a backfill hook", FALSE);

    /* no backfill: the strip is left as it was */
    if ((w = open(scr, own != NULL, 10, 20, WW, WH, LAYERS_NOBACKFILL))) {
        SetAPen(w->RPort, PEN_HOOK);
        scroll(w->RPort, "no backfill", TRUE, 0, 20);
        pixel(w->RPort, "the rows scrolled in are left alone", 10, WH - 5, PEN_FILL);
        scroll(w->RPort, "no backfill", FALSE, 0, 20);
        pixel(w->RPort, "ScrollRaster: the rows scrolled in", 10, WH - 5, PEN_BG);
        CloseWindow(w);
    } else
        check("window with no backfill", FALSE);

    /* the default backfill: pen 0 */
    if ((w = open(scr, own != NULL, 10, 20, WW, WH, NULL))) {
        scroll(w->RPort, "default backfill", TRUE, 0, 20);
        pixel(w->RPort, "the rows scrolled in are pen 0", 10, WH - 5, 0);
        scroll(w->RPort, "default backfill", FALSE, 0, 20);
        pixel(w->RPort, "ScrollRaster: the rows scrolled in", 10, WH - 5, PEN_BG);
        CloseWindow(w);
    } else
        check("plain window", FALSE);

    /* a bitmap without a layer */
    if ((bm = AllocBitMap(WW, WH, GetBitMapAttr(scr->RastPort.BitMap, BMA_DEPTH), BMF_MINPLANES,
                          scr->RastPort.BitMap))) {
        struct RastPort rp;
        InitRastPort(&rp);
        rp.BitMap = bm;
        scroll(&rp, "no layer", TRUE, 0, 20);
        pixel(&rp, "moved rows keep their colour", 10, 10, PEN_FILL);
        pixel(&rp, "the rows scrolled in are pen 0", 10, WH - 5, 0);
        scroll(&rp, "no layer", FALSE, 0, 20);
        pixel(&rp, "ScrollRaster: the rows scrolled in", 10, WH - 5, PEN_BG);
        WaitBlit();
        FreeBitMap(bm);
    } else
        check("bitmap", FALSE);

    printf("scrollbf: %d of %d checks failed\n", failed, checks);
    if (own) CloseScreen(own);
    else UnlockPubScreen(NULL, scr);
    CloseLibrary((struct Library *)GfxBase);
    CloseLibrary((struct Library *)IntuitionBase);
    return failed ? 5 : 0;
}
