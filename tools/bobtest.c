/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * bobtest [MODEID=$7A000001] [STEPS=12] : Bobs moved over a screen, as
 * Workbench does with the files of a drag (PR #87).
 *
 * 1 to 60 Bobs move step by step over a picture, first in rows like files
 * shown by name, then anywhere, over each other and over the edges. After
 * every fourth step the whole screen is compared with what the list should
 * give, and with the bare picture once they are gone. Prints the time a
 * step takes for each number of Bobs, the wrong cases, and
 * "bobtest: N of M checks failed".
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <devices/timer.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <graphics/gfx.h>
#include <graphics/gfxmacros.h>
#include <graphics/gels.h>
#include <graphics/rastport.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/dos.h>
#include <proto/timer.h>
#include <proto/cybergraphics.h>
#include <cybergraphx/cybergraphics.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Device *TimerBase;
struct Library *CyberGfxBase;

#define MOST 60
#define BW 6                            /* words wide: a name of 12 letters */
#define BH 8

static struct VSprite vs[MOST], head, tail;
static struct Bob bob[MOST];
static struct GelsInfo gi;
static WORD nextLine[8];
static WORD *lastColor[8];
static struct collTable coll;
static UWORD *image, *shadow, *lines, *saves;     /* chip RAM, MOST of each */
static UBYTE *want, *line, *rgb;
static struct RastPort trp;
static WORD W, H;
static LONG checks, bad;

static ULONG seed = 1;
static LONG rnd(LONG n)
{
    seed = seed * 1103515245UL + 12345UL;
    return (LONG)((seed >> 8) % (ULONG)n);
}

static UBYTE ground(WORD x, WORD y) { return 8 + (((x >> 4) * 7 + (y >> 3) * 13) & 127); }

static void picture(struct RastPort *rp)
{
    WORD x, y;
    SetDrMd(rp, JAM1);
    for (y = 0; y < H; y += 8)
        for (x = 0; x < W; x += 16) {
            SetAPen(rp, ground(x, y));
            RectFill(rp, x, y, x + 15 < W ? x + 15 : W - 1, y + 7 < H ? y + 7 : H - 1);
        }
}

static void setup(WORD i)
{
    UWORD *im = image + i * BW * BH * 2, *sh = shadow + i * BW * BH;
    WORD k;
    memset(&vs[i], 0, sizeof(vs[i]));
    memset(&bob[i], 0, sizeof(bob[i]));
    for (k = 0; k < BW * BH; k++) {
        sh[k] = rnd(65536) | rnd(65536);
        im[k] = rnd(65536);
        im[k + BW * BH] = rnd(65536);
    }
    vs[i].Flags = SAVEBACK | OVERLAY;
    vs[i].Width = BW; vs[i].Height = BH; vs[i].Depth = 2;
    vs[i].ImageData = (WORD *)im;
    vs[i].CollMask = (WORD *)sh;
    vs[i].BorderLine = (WORD *)(lines + i * BW);
    vs[i].PlanePick = 3;
    vs[i].VSBob = &bob[i];
    bob[i].BobVSprite = &vs[i];
    bob[i].ImageShadow = (WORD *)sh;
    bob[i].SaveBuffer = (WORD *)(saves + i * (BW + 1) * BH * 8);
}

/* what the screen should hold with the Bobs on the list, in its order */
static void expected(void)
{
    struct VSprite *v;
    WORD x, y;
    for (y = 0; y < H; y++)
        for (x = 0; x < W; x++)
            want[(LONG)y * W + x] = ground(x, y);
    for (v = head.NextVSprite; v && v != &tail; v = v->NextVSprite)
        for (y = 0; y < BH; y++)
            for (x = 0; x < BW * 16; x++) {
                WORD k = y * BW + (x >> 4), sx = v->X + x, sy = v->Y + y;
                UWORD m = 0x8000 >> (x & 15);
                if (sx < 0 || sy < 0 || sx >= W || sy >= H ||
                    !(((UWORD *)v->VSBob->ImageShadow)[k] & m))
                    continue;
                want[(LONG)sy * W + sx] = ((((UWORD *)v->ImageData)[k] & m) ? 1 : 0) |
                                          ((((UWORD *)v->ImageData)[k + BW * BH] & m) ? 2 : 0);
            }
}

/* a row's pens. In RGB, which the pens' colours tell apart: ReadPixelLine8 on
 * a hi- or true-colour screen looks for the nearest of 256 at each pixel. */
static void row(struct RastPort *rp, WORD y)
{
    UBYTE *p = rgb;
    WORD x;
    if (!CyberGfxBase || !ReadPixelArray(rgb, 0, 0, W * 3, rp, 0, y, W, 1, RECTFMT_RGB)) {
        ReadPixelLine8(rp, 0, y, W, line, &trp);
        return;
    }
    for (x = 0; x < W; x++, p += 3)
        line[x] = (p[0] >> 5) | ((p[1] >> 5) << 3) | ((p[2] >> 6) << 6);
}

static void compare(struct RastPort *rp, const char *what, WORD n, WORD step)
{
    LONG wrong = 0, fx = 0, fy = 0;
    WORD x, y;
    expected();
    for (y = 0; y < H; y++) {
        row(rp, y);
        if (!memcmp(line, want + (LONG)y * W, W)) continue;
        for (x = 0; x < W; x++)
            if (line[x] != want[(LONG)y * W + x] && !wrong++) { fx = x; fy = y; }
    }
    checks++;
    if (wrong) {
        bad++;
        printf("  WRONG %s, %d Bobs, step %d: %d pixels, the first at %d,%d\n", what, n, step, wrong, fx, fy);
    }
}

static void pass(struct RastPort *rp, struct ViewPort *vp)
{
    SortGList(rp);
    DrawGList(rp, vp);
}

/* the background under a Bob in every colour the screen has, not the pens' own:
 * back as it was after a move? (RGB; at 8 bits these are pens and all is as in run) */
static void colours(struct RastPort *rp, struct ViewPort *vp)
{
    static UBYTE put[128 * 3], before[24][128 * 3], after[128 * 3];
    WORD x, y, wrong = 0;
    if (!CyberGfxBase || GetBitMapAttr(rp->BitMap, BMA_DEPTH) <= 8) return;
    for (y = 0; y < 24; y++) {
        for (x = 0; x < 128; x++) { put[x * 3] = x * 2; put[x * 3 + 1] = y * 10; put[x * 3 + 2] = 255 - x - y; }
        WritePixelArray(put, 0, 0, sizeof(put), rp, 40, 40 + y, 128, 1, RECTFMT_RGB);
        ReadPixelArray(before[y], 0, 0, sizeof(before[y]), rp, 40, 40 + y, 128, 1, RECTFMT_RGB);
    }
    setup(0);
    vs[0].X = 50; vs[0].Y = 46;
    AddBob(&bob[0], rp);
    pass(rp, vp);
    vs[0].X += 5;
    pass(rp, vp);
    RemBob(&bob[0]);
    pass(rp, vp);
    pass(rp, vp);
    for (y = 0; y < 24; y++) {
        ReadPixelArray(after, 0, 0, sizeof(after), rp, 40, 40 + y, 128, 1, RECTFMT_RGB);
        for (x = 0; x < 128; x++) if (memcmp(after + x * 3, before[y] + x * 3, 3)) wrong++;
    }
    checks++;
    if (wrong) bad++;
    printf("  all colours back after a move: %s (%d pixels wrong)\n", wrong ? "WRONG" : "ok", wrong);
}

/* n Bobs, steps moves; edges: anywhere, over each other and the edges */
static void run(struct RastPort *rp, struct ViewPort *vp, WORD n, WORD steps, BOOL edges, const char *what)
{
    struct EClockVal a, b;
    ULONG sum = 0, most = 0, hz = 1, t;
    WORD i, s, dx = 3, dy = 1;

    picture(rp);
    for (i = 0; i < n; i++) {
        setup(i);
        if (edges) { vs[i].X = rnd(W + 60) - 60; vs[i].Y = rnd(H + 6) - 6; }
        else { vs[i].X = 20 + (i / 30) * 120; vs[i].Y = 20 + (i % 30) * 9; }
        AddBob(&bob[i], rp);
    }
    for (s = 0; s < steps; s++) {
        for (i = 0; i < n; i++) {
            if (edges) { vs[i].X += rnd(41) - 20; vs[i].Y += rnd(21) - 10; }
            else { vs[i].X += dx; vs[i].Y += dy; }
        }
        hz = ReadEClock(&a);
        pass(rp, vp);
        ReadEClock(&b);
        t = b.ev_lo - a.ev_lo;
        sum += t;
        if (t > most) most = t;
        if ((s & 3) == 3) compare(rp, what, n, s);
    }
    if (n > 2) {                        /* one leaves at once, the others stay */
        RemIBob(&bob[n / 2], rp, vp);
        compare(rp, "after RemIBob", n, s);
    }
    for (i = 0; i < n; i++)
        if (n <= 2 || i != n / 2) RemBob(&bob[i]);
    pass(rp, vp);
    pass(rp, vp);
    compare(rp, "after the last is gone", n, s);
    hz /= 1000;
    printf("  %-9s %2d Bobs: %4u.%02u ms a step, %4u.%02u the longest\n", what, n,
           sum / steps / hz, sum / steps % hz * 100 / hz, most / hz, most % hz * 100 / hz);
}

int main(void)
{
    static const WORD many[] = { 1, 5, 16, 17, 39, 60 };
    LONG args[2] = { 0, 0 };
    struct RDArgs *rd = ReadArgs("MODEID/K,STEPS/K/N", args, NULL);
    char *id = args[0] ? (char *)args[0] : "$7A000001";
    WORD steps = args[1] ? *(LONG *)args[1] : 12, i;
    struct timerequest tr;
    struct Screen *s;
    struct Window *w = NULL;

    memset(&tr, 0, sizeof(tr));
    if (OpenDevice("timer.device", UNIT_ECLOCK, (struct IORequest *)&tr, 0)) return 20;
    TimerBase = tr.tr_node.io_Device;
    s = OpenScreenTags(NULL, SA_DisplayID, strtoul(id + (*id == '$'), NULL, 16), SA_Depth, 8,
                       SA_Title, (ULONG)"bobtest", SA_ShowTitle, FALSE, SA_Quiet, TRUE, TAG_DONE);
    if (!s) {
        printf("bobtest: no screen in %s\n", id);
        CloseDevice((struct IORequest *)&tr);
        if (rd) FreeArgs(rd);
        return 5;
    }
    for (i = 0; i < 256; i++)           /* no two alike in 15 bits: ReadPixel finds a pen by its colour */
        SetRGB32(&s->ViewPort, i, (ULONG)(i & 7) << 29, (ULONG)((i >> 3) & 7) << 29, (ULONG)(i >> 6) << 30);
    W = s->Width & ~15; H = s->Height & ~7;
    w = OpenWindowTags(NULL, WA_Left, 0, WA_Top, 0, WA_Width, W, WA_Height, H, WA_Borderless, TRUE,
                       WA_RMBTrap, TRUE, WA_CustomScreen, (ULONG)s, TAG_DONE);
    image = AllocVec(MOST * BW * BH * 4, MEMF_CHIP | MEMF_CLEAR);
    shadow = AllocVec(MOST * BW * BH * 2, MEMF_CHIP | MEMF_CLEAR);
    lines = AllocVec(MOST * BW * 2, MEMF_CHIP | MEMF_CLEAR);
    saves = AllocVec(MOST * (BW + 1) * BH * 16, MEMF_CHIP | MEMF_CLEAR);
    want = AllocVec((ULONG)W * H, MEMF_ANY);
    line = AllocVec(W + 16, MEMF_ANY);
    rgb = AllocVec(W * 3, MEMF_ANY);
    CyberGfxBase = OpenLibrary("cybergraphics.library", 40);
    InitRastPort(&trp);
    trp.BitMap = AllocBitMap(W, 1, 8, 0, NULL);
    if (!w || !image || !shadow || !lines || !saves || !want || !line || !rgb || !trp.BitMap)
        printf("bobtest: no window or no memory\n"), bad++;
    else {
        printf("mode %s %dx%d\n", id, W, H);
        gi.nextLine = nextLine; gi.lastColor = lastColor; gi.collHandler = &coll;
        gi.sprRsrvd = 0;
        gi.rightmost = W - 1; gi.bottommost = H - 1;
        w->RPort->GelsInfo = &gi;
        InitGels(&head, &tail, &gi);
        colours(w->RPort, &s->ViewPort);
        for (i = 0; i < (WORD)(sizeof(many) / sizeof(many[0])); i++)
            run(w->RPort, &s->ViewPort, many[i], steps, FALSE, "in rows");
        run(w->RPort, &s->ViewPort, 12, steps, TRUE, "anywhere");
        run(w->RPort, &s->ViewPort, MOST, steps, TRUE, "anywhere");
        w->RPort->GelsInfo = NULL;
    }
    if (trp.BitMap) { WaitBlit(); FreeBitMap(trp.BitMap); }
    if (CyberGfxBase) CloseLibrary(CyberGfxBase);
    FreeVec(rgb); FreeVec(line); FreeVec(want); FreeVec(saves); FreeVec(lines); FreeVec(shadow); FreeVec(image);
    if (w) CloseWindow(w);
    CloseScreen(s);
    CloseDevice((struct IORequest *)&tr);
    if (rd) FreeArgs(rd);
    printf("bobtest: %d of %d checks failed\n", bad, checks);
    return bad ? 5 : 0;
}
