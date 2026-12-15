/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * elltest [MODEID=$7A000001] [N=300] [SEED=1] [ONLY=n] : DrawEllipse on a
 * screen against graphics.library's own DrawEllipse in a planar bitmap.
 *
 * PrismD draws DrawEllipse (and DrawCircle, a macro for it) itself
 * (src/ellipse.h) where the ROM plots every dot through its generic path;
 * the two have to agree in every pixel. Each case draws the same one to
 * four random ellipses into both - radii down to 0, flat and tall ones,
 * circles - in a random draw mode, pen, line pattern and (at 8 bits) write
 * mask and COMPLEMENT, at a different place each time, and compares all
 * pixels and the pen position afterwards. Prints each wrong case (ONLY=n
 * runs that one alone) and "elltest: N of M checks failed".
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
#include <string.h>

struct IntuitionBase *IntuitionBase;
struct GfxBase *GfxBase;

#define W 128
#define H 96
#define STRIDE ((W + 15) & ~15)             /* ReadPixelArray8 rows are a multiple of 16 wide */
static UBYTE pa[STRIDE * H], pb[STRIDE * H];
static struct RastPort trp;

static ULONG seed;
static LONG rnd(LONG n)
{
    seed = seed * 1103515245UL + 12345UL;
    return (LONG)((seed >> 8) % (ULONG)n);
}

static BOOL deep;                       /* more than 8 bits: COMPLEMENT inverts the colour, not the pen */

static struct { WORD cx, cy, a, b; UBYTE dm, pen, bpen, mask; UWORD ptrn; } ell[4];
static WORD nell;

static void figure(void)
{
    static const UBYTE modes[8] = { JAM1, JAM2, COMPLEMENT, JAM1 | INVERSVID, JAM2 | INVERSVID, JAM1, JAM2, JAM1 };
    WORD i;
    nell = 1 + rnd(4);
    for (i = 0; i < nell; i++) {
        WORD a, b;
        switch (rnd(6)) {
        case 0:  a = rnd(3); b = rnd(40); break;                /* tall and thin */
        case 1:  a = rnd(60); b = rnd(3); break;                /* flat */
        case 2:  a = b = rnd(45); break;                        /* a circle */
        default: a = rnd(62); b = rnd(46); break;
        }
        ell[i].a = a; ell[i].b = b;
        ell[i].cx = 1 + a + rnd(W - 2 - 2 * a);
        ell[i].cy = 1 + b + rnd(H - 2 - 2 * b);
        ell[i].dm = modes[rnd(8)];
        if (deep && ell[i].dm == COMPLEMENT) ell[i].dm = JAM2;
        ell[i].pen = 1 + rnd(127);
        ell[i].bpen = 130 + rnd(16);
        ell[i].mask = (!deep && !rnd(4)) ? (UBYTE)rnd(256) : 0xff;
        ell[i].ptrn = rnd(3) ? 0xffff : (UWORD)rnd(65536);
    }
}

static void play(struct RastPort *rp, WORD ox, WORD oy, UBYTE back)
{
    WORD i;
    SetDrMd(rp, JAM1);
    SetWrMsk(rp, 0xff);
    SetDrPt(rp, 0xffff);
    SetAPen(rp, back);
    RectFill(rp, ox, oy, ox + W - 1, oy + H - 1);
    Move(rp, ox + 7, oy + 9);
    for (i = 0; i < nell; i++) {
        SetAPen(rp, ell[i].pen);
        SetBPen(rp, ell[i].bpen);
        SetDrMd(rp, ell[i].dm);
        SetWrMsk(rp, ell[i].mask);
        SetDrPt(rp, ell[i].ptrn);
        DrawEllipse(rp, ox + ell[i].cx, oy + ell[i].cy, ell[i].a, ell[i].b);
    }
    SetDrMd(rp, JAM1);
    SetWrMsk(rp, 0xff);
    SetDrPt(rp, 0xffff);
}

int main(void)
{
    LONG args[4] = { 0, 0, 0, 0 };
    struct RDArgs *rd;
    struct Screen *own = NULL, *scr;
    struct Window *w = NULL;
    struct BitMap *bm = NULL;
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
    {
        /* always a screen of its own: its 256 colours have to be told apart */
        char *a = args[0] ? (char *)args[0] : "$7A000001";
        own = OpenScreenTags(NULL, SA_DisplayID, strtoul(a + (*a == '$'), NULL, 16), SA_Depth, 8,
                             SA_Title, (ULONG)"elltest", SA_ShowTitle, FALSE, TAG_DONE);
        if (!own) {
            printf("elltest: no screen in %s\n", a);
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
    }
    if (rd) FreeArgs(rd);

    if (scr)
        w = OpenWindowTags(NULL, WA_Left, 32, WA_Top, 32, WA_Width, W + 80, WA_Height, H + 40,
                           WA_Borderless, TRUE, WA_RMBTrap, TRUE,
                           WA_CustomScreen, (ULONG)scr, TAG_DONE);
    bm = AllocBitMap(W + 80, H + 40, 8, BMF_CLEAR, NULL);
    InitRastPort(&trp);
    trp.BitMap = AllocBitMap(STRIDE, 1, 8, 0, NULL);
    if (!w || !bm || !trp.BitMap)
        printf("elltest: no window or no memory\n");
    else {
        struct RastPort nrp;
        ULONG s0 = seed;

        deep = GetBitMapAttr(scr->RastPort.BitMap, BMA_DEPTH) > 8;
        InitRastPort(&nrp);
        nrp.BitMap = bm;

        for (c = 0; c < n; c++) {
            LONG x, y, wrong = 0, fx = 0, fy = 0, fa = 0, fb = 0;
            WORD ox, oy, i;
            UBYTE back;
            BOOL pen;
            seed = s0 + c * 7919UL;
            back = rnd(4);
            ox = 20 + rnd(40); oy = 10 + rnd(20);
            figure();
            if (only >= 0 && c != only)
                continue;
            play(&nrp, ox, oy, back);
            play(w->RPort, ox, oy, back);
            WaitBlit();
            /* whole rows at a time; a pixel at a time only on a row that differs */
            ReadPixelArray8(&nrp, ox, oy, ox + W - 1, oy + H - 1, pa, &trp);
            ReadPixelArray8(w->RPort, ox, oy, ox + W - 1, oy + H - 1, pb, &trp);
            for (y = 0; y < H; y++)
                if (memcmp(pa + y * STRIDE, pb + y * STRIDE, W))
                    for (x = 0; x < W; x++) {
                        LONG a = ReadPixel(&nrp, ox + x, oy + y), b = ReadPixel(w->RPort, ox + x, oy + y);
                        if (a != b && !wrong++) { fx = x; fy = y; fa = a; fb = b; }
                    }
            pen = nrp.cp_x != w->RPort->cp_x || nrp.cp_y != w->RPort->cp_y;
            done++;
            if (wrong || pen) {
                bad++;
                printf("case %ld WRONG: %ld pixels, first at %ld,%ld native %ld screen %ld; pen at %d,%d native %d,%d;",
                       (long)c, (long)wrong, (long)fx, (long)fy, (long)fa, (long)fb,
                       w->RPort->cp_x - ox, w->RPort->cp_y - oy, nrp.cp_x - ox, nrp.cp_y - oy);
                for (i = 0; i < nell; i++)
                    printf(" E%d,%d,%d,%d mode %d mask $%x ptrn $%x", ell[i].cx, ell[i].cy, ell[i].a, ell[i].b,
                           ell[i].dm, ell[i].mask, ell[i].ptrn);
                printf("\n");
            }
        }
        printf("elltest: %ld of %ld checks failed\n", (long)bad, (long)done);
    }
    if (bm) { WaitBlit(); FreeBitMap(bm); }
    if (trp.BitMap) FreeBitMap(trp.BitMap);
    if (w) CloseWindow(w);
    if (own) CloseScreen(own);
    CloseLibrary((struct Library *)GfxBase);
    CloseLibrary((struct Library *)IntuitionBase);
    return bad ? 5 : 0;
}
