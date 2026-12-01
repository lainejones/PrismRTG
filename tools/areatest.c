/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * areatest [MODEID=$7A000001] [N=300] [SEED=1] [ONLY=n] : AreaEnd on a screen
 * against graphics.library's own AreaEnd in a planar bitmap in chip RAM.
 *
 * PrismD makes AreaEnd's mask itself (src/area.c) where the ROM uses the
 * Amiga's blitter; the two have to agree in every pixel. Each case draws
 * the same random figures into both - triangles, polygons that cross
 * themselves, stairs with horizontal and vertical edges, several polygons
 * in one AreaEnd, open ones, ellipses down to a radius of 0, lines and
 * points - in a random draw mode (COMPLEMENT only at 8 bits), with or without an area pattern and an
 * outline pen, at a different place each time (the same in both, an area
 * pattern starts at the bitmap's corner), and compares all pixels. Prints each wrong case (ONLY=n runs that one alone) and
 * "areatest: N of M checks failed".
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <graphics/gfx.h>
#include <graphics/gfxmacros.h>
#include <graphics/rastport.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/dos.h>
#include <stdio.h>
#include <stdlib.h>

struct IntuitionBase *IntuitionBase;
struct GfxBase *GfxBase;

#define W 128
#define H 96
#define MAXV 40

static ULONG seed;
static LONG rnd(LONG n)
{
    seed = seed * 1103515245UL + 12345UL;
    return (LONG)((seed >> 8) % (ULONG)n);
}

static UWORD pat2[2], pat4[4];
static BOOL deep;                       /* more than 8 bits: COMPLEMENT inverts the colour, not the pen */

/* one figure list, the same for both RastPorts: op 0 move, 1 draw, 2 ellipse, 3 end */
static struct { UBYTE op; WORD a, b, c, d; } ops[64];
static WORD nops;

static void op(UBYTE o, WORD a, WORD b, WORD c, WORD d)
{
    if (nops < 63) {
        ops[nops].op = o; ops[nops].a = a; ops[nops].b = b; ops[nops].c = c; ops[nops].d = d;
        nops++;
    }
}

static WORD rx(void) { return 2 + rnd(W - 4); }
static WORD ry(void) { return 2 + rnd(H - 4); }

static void polygon(WORD n, BOOL close)
{
    WORD i, x0 = rx(), y0 = ry();
    op(0, x0, y0, 0, 0);
    for (i = 1; i < n; i++)
        op(1, rx(), ry(), 0, 0);
    if (close)
        op(1, x0, y0, 0, 0);
}

static void stairs(void)
{
    WORD x = rx(), y = ry(), i, n = 3 + rnd(8), x0 = x, y0 = y;
    op(0, x, y, 0, 0);
    for (i = 0; i < n; i++) {
        switch (rnd(4)) {
        case 0: x = rx(); break;                        /* horizontal */
        case 1: y = ry(); break;                        /* vertical */
        case 2: x = rx(); y = ry(); break;
        default: break;                                 /* the same point again */
        }
        op(1, x, y, 0, 0);
    }
    if (rnd(2))
        op(1, x0, y0, 0, 0);
}

static void ellipse(void)
{
    WORD a = rnd(4) ? rnd(40) : rnd(3), b = rnd(4) ? rnd(30) : rnd(3);
    WORD cx = 2 + a + rnd(W - 4 - 2 * a), cy = 2 + b + rnd(H - 4 - 2 * b);
    op(2, cx, cy, a, b);
}

static void figure(void)
{
    nops = 0;
    switch (rnd(10)) {
    case 0: polygon(3, FALSE); break;
    case 1: polygon(3 + rnd(8), rnd(2)); break;
    case 2: stairs(); break;
    case 3: polygon(3 + rnd(4), rnd(2)); polygon(3 + rnd(4), rnd(2)); break;
    case 4: ellipse(); break;
    case 5: ellipse(); op(3, 0, 0, 0, 0); polygon(3 + rnd(4), FALSE); break;
    case 6: polygon(1 + rnd(2), rnd(2)); break;         /* a point, a line */
    case 7: polygon(4, FALSE); op(3, 0, 0, 0, 0); ellipse(); op(3, 0, 0, 0, 0); stairs(); break;
    case 8: ellipse(); ellipse(); break;                /* two ellipses, one AreaEnd */
    default: stairs(); polygon(3, FALSE); op(0, rx(), ry(), 0, 0); break;   /* ends on a move */
    }
    op(3, 0, 0, 0, 0);
}

static void play(struct RastPort *rp, WORD ox, WORD oy, LONG st)
{
    WORD i;
    UBYTE dm = (st >> 4) & 7;
    static const UBYTE modes[8] = { JAM1, JAM2, COMPLEMENT, JAM1 | INVERSVID, JAM2 | INVERSVID, JAM1, JAM2, JAM1 };

    SetDrMd(rp, JAM1);
    SetAfPt(rp, NULL, 0);
    BNDRYOFF(rp);
    SetAPen(rp, (st >> 20) & 3);
    RectFill(rp, ox, oy, ox + W - 1, oy + H - 1);
    SetAPen(rp, 1 + ((st >> 8) & 127));
    SetBPen(rp, 130 + ((st >> 16) & 15));
    SetDrMd(rp, deep && modes[dm] == COMPLEMENT ? JAM2 : modes[dm]);
    switch (st & 3) {
    case 1: SetAfPt(rp, pat2, 1); break;
    case 2: SetAfPt(rp, pat4, 2); break;
    default: break;
    }
    if (st & 4)
        SetOPen(rp, 200 + ((st >> 22) & 7));
    for (i = 0; i < nops; i++)
        switch (ops[i].op) {
        case 0: AreaMove(rp, ox + ops[i].a, oy + ops[i].b); break;
        case 1: AreaDraw(rp, ox + ops[i].a, oy + ops[i].b); break;
        case 2: AreaEllipse(rp, ox + ops[i].a, oy + ops[i].b, ops[i].c, ops[i].d); break;
        default: AreaEnd(rp); break;
        }
    BNDRYOFF(rp);
    SetAfPt(rp, NULL, 0);
    SetDrMd(rp, JAM1);
}

int main(void)
{
    LONG args[4] = { 0, 0, 0, 0 };
    struct RDArgs *rd;
    struct Screen *own = NULL, *scr;
    struct Window *w = NULL;
    struct BitMap *bm = NULL;
    PLANEPTR ras1 = NULL, ras2 = NULL;
    LONG n = 300, only = -1, bad = 0, done = 0, c;

    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 39);
    if (!IntuitionBase || !GfxBase)
        return 20;
    seed = 1;
    rd = ReadArgs("MODEID/K,N/K/N,SEED/K/N,ONLY/K/N", args, NULL);
    if (args[1]) n = *(LONG *)args[1];
    if (args[2]) seed = *(LONG *)args[2];
    if (args[3]) only = *(LONG *)args[3];
    if (args[0]) {
        char *a = (char *)args[0];
        own = OpenScreenTags(NULL, SA_DisplayID, strtoul(a + (*a == '$'), NULL, 16), SA_Depth, 8,
                             SA_Title, (ULONG)"areatest", SA_ShowTitle, FALSE, TAG_DONE);
        if (!own) {
            printf("areatest: no screen in %s\n", a);
            if (rd) FreeArgs(rd);
            return 10;
        }
        {   /* 256 colours no two of which are alike in 15 bits either: on a
             * hi- or true-colour screen ReadPixel finds the pen by its colour */
            LONG i;
            for (i = 0; i < 256; i++)
                SetRGB32(&own->ViewPort, i, (ULONG)(i & 7) << 29, (ULONG)((i >> 3) & 7) << 29,
                         (ULONG)(i >> 6) << 30);
        }
        scr = own;
    } else
        scr = LockPubScreen(NULL);
    if (rd) FreeArgs(rd);

    if (scr)
        w = OpenWindowTags(NULL, WA_Left, 32, WA_Top, 32, WA_Width, W + 80, WA_Height, H + 40,
                           WA_Borderless, TRUE, WA_RMBTrap, TRUE,
                           own ? WA_CustomScreen : WA_PubScreen, (ULONG)scr, TAG_DONE);
    bm = AllocBitMap(W + 80, H + 40, 8, BMF_CLEAR, NULL);
    ras1 = AllocRaster(W + 64, H + 8);
    ras2 = AllocRaster(W + 64, H + 8);
    if (!w || !bm || !ras1 || !ras2)
        printf("areatest: no window or no memory\n");
    else {
        static UBYTE ab1[MAXV * 5], ab2[MAXV * 5];
        static struct AreaInfo ai1, ai2;
        static struct TmpRas tr1, tr2;
        struct RastPort nrp;
        ULONG s0 = seed;

        deep = GetBitMapAttr(scr->RastPort.BitMap, BMA_DEPTH) > 8;

        InitRastPort(&nrp);
        nrp.BitMap = bm;
        InitArea(&ai1, ab1, MAXV);
        InitArea(&ai2, ab2, MAXV);
        InitTmpRas(&tr1, ras1, RASSIZE(W + 64, H + 8));
        InitTmpRas(&tr2, ras2, RASSIZE(W + 64, H + 8));
        nrp.AreaInfo = &ai1; nrp.TmpRas = &tr1;
        w->RPort->AreaInfo = &ai2; w->RPort->TmpRas = &tr2;

        for (c = 0; c < n; c++) {
            LONG st, x, y, wrong = 0, fx = 0, fy = 0, fa = 0, fb = 0;
            WORD ox, oy;
            seed = s0 + c * 7919UL;
            pat2[0] = rnd(65536); pat2[1] = rnd(65536);
            pat4[0] = rnd(65536); pat4[1] = rnd(65536); pat4[2] = rnd(65536); pat4[3] = rnd(65536);
            st = rnd(65536) | (rnd(4096) << 16);
            ox = 20 + rnd(40); oy = 10 + rnd(20);
            figure();
            if (only >= 0 && c != only)
                continue;
            play(&nrp, ox, oy, st);
            play(w->RPort, ox, oy, st);
            WaitBlit();
            for (y = 0; y < H; y++)
                for (x = 0; x < W; x++) {
                    LONG a = ReadPixel(&nrp, ox + x, oy + y), b = ReadPixel(w->RPort, ox + x, oy + y);
                    if (a != b && !wrong++) { fx = x; fy = y; fa = a; fb = b; }
                }
            done++;
            if (wrong) {
                WORD i;
                bad++;
                printf("case %ld WRONG: %ld pixels, first at %ld,%ld native %ld screen %ld; state $%lx at %ld,%ld:",
                       (long)c, (long)wrong, (long)fx, (long)fy, (long)fa, (long)fb, (unsigned long)st,
                       (long)ox, (long)oy);
                for (i = 0; i < nops; i++)
                    switch (ops[i].op) {
                    case 0: printf(" M%d,%d", ops[i].a, ops[i].b); break;
                    case 1: printf(" D%d,%d", ops[i].a, ops[i].b); break;
                    case 2: printf(" E%d,%d,%d,%d", ops[i].a, ops[i].b, ops[i].c, ops[i].d); break;
                    default: printf(" END"); break;
                    }
                printf("\n");
            }
        }
        w->RPort->AreaInfo = NULL;
        w->RPort->TmpRas = NULL;
        printf("areatest: %ld of %ld checks failed\n", (long)bad, (long)done);
    }
    if (ras1) FreeRaster(ras1, W + 64, H + 8);
    if (ras2) FreeRaster(ras2, W + 64, H + 8);
    if (bm) { WaitBlit(); FreeBitMap(bm); }
    if (w) CloseWindow(w);
    if (own) CloseScreen(own);
    else if (scr) UnlockPubScreen(NULL, scr);
    CloseLibrary((struct Library *)GfxBase);
    CloseLibrary((struct Library *)IntuitionBase);
    return bad ? 5 : 0;
}
