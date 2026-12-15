/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * texttest [MODEID=$7A000001] : Text on a screen against graphics.library's
 * own Text in a planar bitmap, in every soft style.
 *
 * PrismD draws Text itself. A program that draws a line of a list with a
 * character count worked out from the font's width (Directory Opus 5's
 * listers, with links in bold) relies on styled text being exactly as wide
 * as the ROM makes it: bold must not move the characters apart. Each case
 * is a font, a soft style (plain, bold, italic, underlined and their
 * combinations), a draw mode and a character spacing; the pixels and the
 * pen position afterwards have to be those of the ROM. Prints each wrong
 * case and "texttest: N of M checks failed".
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <graphics/gfx.h>
#include <graphics/gfxmacros.h>
#include <graphics/rastport.h>
#include <graphics/text.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/diskfont.h>
#include <proto/dos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct IntuitionBase *IntuitionBase;
struct GfxBase *GfxBase;
struct Library *DiskfontBase;

#define W 600
#define H 56

#define STRIDE ((W + 15) & ~15)             /* ReadPixelArray8 rows are a multiple of 16 wide */
static UBYTE pa[STRIDE * H], pb[STRIDE * H];

static const char full[] = "Disk.info  1056 14-Mar-26 ----rwed Wij/_gy";
static const char *line = full;
static WORD len = sizeof(full) - 1;

static void play(struct RastPort *rp, struct TextFont *tf, UBYTE style, UBYTE dm, WORD sp, WORD ox, WORD oy)
{
    SetDrMd(rp, JAM1);
    SetAPen(rp, 1);
    RectFill(rp, ox, oy, ox + W - 1, oy + H - 1);
    SetFont(rp, tf);
    SetSoftStyle(rp, style, FSF_BOLD | FSF_ITALIC | FSF_UNDERLINED);
    rp->TxSpacing = sp;
    SetAPen(rp, 2);
    SetBPen(rp, 3);
    SetDrMd(rp, dm);
    Move(rp, ox + 12, oy + 8 + tf->tf_Baseline);
    {
        /* as much of the line as stays inside the bitmap: the ROM does not clip there */
        WORD n = (sp && len > 20) ? len - 12 : len;
        while (n > 1 && TextLength(rp, line, n) > W - 60)
            n--;
        Text(rp, line, n);
    }
    Text(rp, "ab", 2);                      /* a second call goes on from the pen position */
    SetSoftStyle(rp, 0, FSF_BOLD | FSF_ITALIC | FSF_UNDERLINED);
    rp->TxSpacing = 0;
    SetDrMd(rp, JAM1);
}

int main(void)
{
    static struct TextAttr want[] = {
        { "topaz.font", 8, 0, FPF_ROMFONT }, { "topaz.font", 9, 0, FPF_ROMFONT },
        { "helvetica.font", 11, 0, 0 }, { "times.font", 13, 0, 0 }, { "courier.font", 13, 0, 0 },
        { "XEN.font", 9, 0, 0 }, { "times.font", 24, 0, 0 }, { "helvetica.font", 24, 0, 0 },
        { "courier.font", 24, 0, 0 }, { "topaz.font", 11, 0, 0 }, { "diamond.font", 20, 0, 0 },
        { "emerald.font", 20, 0, 0 }, { "garnet.font", 16, 0, 0 }, { "opal.font", 12, 0, 0 }, { "ruby.font", 15, 0, 0 },
        { "sapphire.font", 19, 0, 0 },
    };
    LONG args[2] = { 0, 0 };
    BOOL dump;
    struct RDArgs *rd;
    struct Screen *scr;
    struct Window *w = NULL;
    struct BitMap *bm = NULL, *tbm = NULL;
    const char *a;
    LONG bad = 0, done = 0, i, f;

    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 39);
    DiskfontBase = OpenLibrary("diskfont.library", 36);
    if (!IntuitionBase || !GfxBase)
        return 20;
    rd = ReadArgs("MODEID/K,DUMP/S", args, NULL);
    dump = args[1] != 0;
    if (dump) { line = "Wij_g/|"; len = 7; }
    a = args[0] ? (const char *)args[0] : "$7A000001";
    scr = OpenScreenTags(NULL, SA_DisplayID, strtoul(a + (*a == '$'), NULL, 16), SA_Depth, 8,
                         SA_Title, (ULONG)"texttest", SA_ShowTitle, FALSE, TAG_DONE);
    if (!scr) {
        printf("texttest: no screen in %s\n", a);
        if (rd) FreeArgs(rd);
        return 10;
    }
    if (rd) FreeArgs(rd);
    for (i = 0; i < 256; i++)
        SetRGB32(&scr->ViewPort, i, (ULONG)(i & 7) << 29, (ULONG)((i >> 3) & 7) << 29, (ULONG)(i >> 6) << 30);
    w = OpenWindowTags(NULL, WA_Left, 16, WA_Top, 30, WA_Width, W + 40, WA_Height, H + 30, WA_Borderless, TRUE,
                       WA_RMBTrap, TRUE, WA_CustomScreen, (ULONG)scr, TAG_DONE);
    bm = AllocBitMap(W + 40, H + 30, 8, BMF_CLEAR, NULL);
    tbm = AllocBitMap(STRIDE, 1, 8, 0, NULL);
    if (!w || !bm || !tbm)
        printf("texttest: no window or no memory\n");
    else {
        struct RastPort nrp, trp;
        InitRastPort(&nrp);
        nrp.BitMap = bm;
        InitRastPort(&trp);
        trp.BitMap = tbm;
        for (f = 0; f < (LONG)(sizeof(want) / sizeof(want[0])); f++) {
            struct TextFont *tf = OpenFont(&want[f]);
            UBYTE style;
            if (tf && tf->tf_YSize != want[f].ta_YSize) { CloseFont(tf); tf = NULL; }
            if (!tf && DiskfontBase)
                tf = OpenDiskFont(&want[f]);
            if (!tf || tf->tf_YSize > H - 12) {
                printf("%s %d: not on this machine, skipped\n", want[f].ta_Name, want[f].ta_YSize);
                if (tf) CloseFont(tf);
                continue;
            }
            for (style = 0; style < 8; style++) {
                WORD v;
                for (v = 0; v < 3; v++) {
                    UBYTE dm = v == 1 ? JAM2 : JAM1;
                    WORD sp = v == 2 ? 2 : 0, ox = 9 + style, oy = 5 + v;
                    LONG x, y, wrong = 0, fx = 0, fy = 0;
                    play(&nrp, tf, style, dm, sp, ox, oy);
                    play(w->RPort, tf, style, dm, sp, ox, oy);
                    WaitBlit();
                    /* whole rows at a time: a pixel at a time takes an hour on a 68030 */
                    ReadPixelArray8(&nrp, ox, oy, ox + W - 1, oy + H - 1, pa, &trp);
                    ReadPixelArray8(w->RPort, ox, oy, ox + W - 1, oy + H - 1, pb, &trp);
                    for (y = 0; y < H; y++)
                        if (memcmp(pa + y * STRIDE, pb + y * STRIDE, W))
                            for (x = 0; x < W; x++)
                                if (ReadPixel(&nrp, ox + x, oy + y) != ReadPixel(w->RPort, ox + x, oy + y) && !wrong++) {
                                    fx = x; fy = y;
                                }
                    done++;
                    if (dump && v < 2) {
                        WORD k;
                        printf("%s %d style %d%s: native, then screen\n", want[f].ta_Name, want[f].ta_YSize, style, v ? " JAM2" : "");
                        for (k = 0; k < 2; k++) {
                            struct RastPort *q = k ? w->RPort : &nrp;
                            for (y = 6; y < 12 + tf->tf_YSize; y++) {
                                char row[100];
                                for (x = 0; x < 96; x++) {
                                    LONG c = ReadPixel(q, ox + x, oy + y);
                                    row[x] = c == 1 ? '.' : c == 2 ? '#' : c == 3 ? '-' : '?';
                                }
                                row[96] = 0;
                                printf("%s\n", row);
                            }
                            printf("\n");
                        }
                    }
                    if (wrong || nrp.cp_x != w->RPort->cp_x || nrp.cp_y != w->RPort->cp_y) {
                        bad++;
                        printf("%s %d style %d%s%s WRONG: %ld pixels (first at %ld,%ld), pen at %d native %d\n",
                               want[f].ta_Name, want[f].ta_YSize, style, dm == JAM2 ? " JAM2" : "",
                               sp ? " spaced" : "", (long)wrong, (long)fx, (long)fy,
                               w->RPort->cp_x - ox, nrp.cp_x - ox);
                    }
                }
            }
            SetFont(&nrp, GfxBase->DefaultFont);
            SetFont(w->RPort, GfxBase->DefaultFont);
            CloseFont(tf);
        }
        printf("texttest: %ld of %ld checks failed\n", (long)bad, (long)done);
    }
    if (bm) { WaitBlit(); FreeBitMap(bm); }
    if (tbm) FreeBitMap(tbm);
    if (w) CloseWindow(w);
    CloseScreen(scr);
    if (DiskfontBase) CloseLibrary(DiskfontBase);
    CloseLibrary((struct Library *)GfxBase);
    CloseLibrary((struct Library *)IntuitionBase);
    return bad ? 5 : 0;
}
