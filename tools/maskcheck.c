/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/* maskcheck.c - BltMaskBitMapRastPort from ordinary and interleaved bitmaps on
 * a board's screen, against what graphics.library does with the same call on
 * a chipset screen, pixel by pixel.
 *
 *   maskcheck MODEID=$7A000001 [SHOW] [TABLE]
 *
 * The mask is given two ways: its rows one plane's row apart ("rows"), and as
 * an interleaved bitmap has them, a row's mask once for every plane ("planes").
 * Chipset screens: ordinary and interleaved. SHOW prints the pens of the
 * first rows of each case that differs. TABLE prints what each minterm does to
 * a bit: a bit set for every (mask, source, screen) that gives 1, 7 = 111.
 * Also checked: an interleaved bitmap in fast RAM drawn into with RectFill
 * and Draw, against the same in chip RAM. */
#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <intuition/screens.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 64
#define H 24
#define DEPTH 4
#define BW (W + 16)                  /* the picture compared: the blit and its surroundings */
#define BH (H + 8)

static UBYTE got[3][BW * BH];

static void run(struct Screen *s, struct BitMap *bm, PLANEPTR mask, UBYTE mt,
                WORD sx, WORD sy, WORD dx, WORD w, WORD h, UBYTE *out)
{
    struct RastPort rp;
    WORD x, y;

    InitRastPort(&rp);
    rp.BitMap = s->RastPort.BitMap;
    SetAPen(&rp, 5);
    RectFill(&rp, 0, 40, BW - 1, 40 + BH - 1);
    BltMaskBitMapRastPort(bm, sx, sy, &rp, dx, 44, w, h, mt, mask);
    WaitBlit();
    for (y = 0; y < BH; y++)
        for (x = 0; x < BW; x++)
            out[y * BW + x] = ReadPixel(&rp, x, 40 + y);
}

static LONG differ(const UBYTE *a, const UBYTE *b)
{
    LONG n = 0, i;
    for (i = 0; i < BW * BH; i++)
        n += a[i] != b[i];
    return n;
}

static void show(const char *what, const UBYTE *a)
{
    WORD x, y;
    printf("    %s\n", what);
    for (y = 4; y < 12; y++) {
        printf("      ");
        for (x = 0; x < BW; x++)
            putchar("0123456789abcdef"[a[y * BW + x] & 15]);
        putchar('\n');
    }
}

/* what minterm mt makes of the eight combinations, -1: not the same everywhere */
static LONG truth(struct Screen *s, struct BitMap *bm, PLANEPTR mask, UBYTE mt)
{
    struct RastPort rp;
    LONG one = 0, zero = 0;
    WORD x, y;

    InitRastPort(&rp);
    rp.BitMap = s->RastPort.BitMap;
    for (y = 0; y < 8; y++) {            /* the screen's pens: another period than source and mask */
        SetAPen(&rp, (y * 5 + 3) & 15);
        RectFill(&rp, 0, 100 + y, 63, 100 + y);
    }
    BltMaskBitMapRastPort(bm, 0, 0, &rp, 0, 100, 64, 8, mt, mask);
    WaitBlit();
    for (y = 0; y < 8; y++)
        for (x = 0; x < 64; x++) {
            UBYTE m = (mask[y * 8 + (x >> 3)] >> (7 - (x & 7))) & 1, d = (y * 5 + 3) & 15;
            UBYTE v = ((x >> 1) + y * 3) & 15, o = ReadPixel(&rp, x, 100 + y), p;
            for (p = 0; p < DEPTH; p++) {
                LONG bit = 1L << (m * 4 + ((v >> p) & 1) * 2 + ((d >> p) & 1));
                if ((o >> p) & 1) one |= bit; else zero |= bit;
            }
        }
    return (one & zero) || (one | zero) != 0xff ? -1 : one;
}

/* RectFill, Draw and a blit into an interleaved bitmap made by hand; the bytes
 * around it must stay (guard rows). -1: no memory of that kind */
#define GUARD 64
static LONG drawn(ULONG kind, struct BitMap *src, UBYTE *copy)
{
    ULONG row = W / 8, size = row * DEPTH * H + 2 * GUARD, i;
    UBYTE *m = AllocMem(size, kind);
    struct BitMap bm;
    struct RastPort rp;

    if (!m) return -1;
    memset(m, 0xa5, size);
    InitBitMap(&bm, DEPTH, W, H);
    bm.BytesPerRow = row * DEPTH;
    for (i = 0; i < DEPTH; i++)
        bm.Planes[i] = m + GUARD + i * row;
    InitRastPort(&rp);
    rp.BitMap = &bm;
    SetAPen(&rp, 6);
    RectFill(&rp, 3, 2, W - 4, H - 1);
    SetAPen(&rp, 9);
    Move(&rp, 0, 0);
    Draw(&rp, W - 1, H - 1);
    BltBitMap(src, 7, 3, &bm, 20, 8, 30, 12, 0xc0, 0xff, NULL);
    WaitBlit();
    memcpy(copy, m, size);
    FreeMem(m, size);
    return size;
}

int main(void)
{
    static const struct { UBYTE mt; WORD sx, sy, dx, w, h; } cases[] = {
        { 0xe0, 0, 0, 0, W, H }, { 0xe0, 5, 3, 9, 40, 17 }, { 0xe0, 17, 1, 2, 33, 20 },
        { 0x20, 0, 0, 0, W, H }, { 0x20, 5, 3, 9, 40, 17 }, { 0x80, 5, 3, 9, 40, 17 },
    };
    LONG args[3] = { 0 };
    struct RDArgs *ra;
    struct Screen *scr[3] = { NULL, NULL, NULL };
    ULONG id = 0x7a000001;
    int k, lay, c, checks = 0, failed = 0;
    BOOL direct;

    if (!(ra = ReadArgs((STRPTR)"MODEID/K,SHOW/S,TABLE/S", args, NULL)))
        return 20;
    if (args[0]) {
        const char *a = (const char *)args[0];
        id = strtoul(a + (*a == '$'), NULL, 16);
    }
    direct = ((id >> 8) & 0xff) != 0;    /* $7A00DDSS, DD 00: 8 bit */
    /* 0: chipset, 1: chipset interleaved, 2: the board */
    for (k = 0; k < 3; k++) {
        scr[k] = OpenScreenTags(NULL, SA_DisplayID, k == 2 ? id : 0x8000UL, SA_Depth, k == 2 ? 8 : DEPTH,
                                SA_Quiet, TRUE, SA_ShowTitle, FALSE, SA_Behind, TRUE,
                                SA_Interleaved, k == 1, TAG_DONE);
        if (!scr[k]) {
            printf("maskcheck: screen %d did not open\n", k);
            failed = 1;
            goto out;
        }
    }
    {   /* pens 0 to 15 told apart on a direct colour screen */
        static ULONG pal[1 + 16 * 3 + 1];
        int i;
        pal[0] = 16UL << 16;
        for (i = 0; i < 16; i++) {
            pal[1 + i * 3] = (i * 0x11UL) << 24;
            pal[2 + i * 3] = ((15 - i) * 0x11UL) << 24;
            pal[3 + i * 3] = 0x40404040;
        }
        for (k = 0; k < 3; k++)
            LoadRGB32(&scr[k]->ViewPort, pal);
    }
    printf("maskcheck $%08lx: chipset screens %s and %s\n", (unsigned long)id,
           GetBitMapAttr(scr[0]->RastPort.BitMap, BMA_FLAGS) & BMF_INTERLEAVED ? "interleaved" : "ordinary",
           GetBitMapAttr(scr[1]->RastPort.BitMap, BMA_FLAGS) & BMF_INTERLEAVED ? "interleaved" : "ordinary");
    /* 0: ordinary, 1: interleaved by AllocBitMap, 2: interleaved by hand (a copy
     * of its structure without graphics' mark: from OS 3.1.4 on the mask's rows
     * are taken differently for the two) */
    for (k = 0; k < 3; k++) {
        struct BitMap *bm = AllocBitMap(W, H, DEPTH, BMF_CLEAR | (k ? BMF_INTERLEAVED : 0), NULL), *own = bm, hand;
        struct RastPort t;
        ULONG row, full;
        BOOL inter;
        WORD x, y, p;
        PLANEPTR mask;

        if (!bm) { failed++; continue; }
        inter = (GetBitMapAttr(bm, BMA_FLAGS) & BMF_INTERLEAVED) != 0;
        full = bm->BytesPerRow;
        row = inter ? full / DEPTH : full;
        printf("  source %s: BytesPerRow %lu, flags %02x, attr %lx, depth %d, planes %lx %lx\n", k == 2 ? "interleaved, by hand" : inter ? "interleaved" : "ordinary",
               (unsigned long)full, bm->Flags, (unsigned long)GetBitMapAttr(bm, BMA_FLAGS), bm->Depth,
               (unsigned long)bm->Planes[0], (unsigned long)bm->Planes[1]);
        if (k && !inter) { failed++; FreeBitMap(own); continue; }
        if (k == 2) {
            hand = *bm;
            hand.pad = 0;
            bm = &hand;
        }
        InitRastPort(&t);
        t.BitMap = bm;
        for (y = 0; y < H; y++)
            for (x = 0; x < W; x++) {
                SetAPen(&t, ((x >> 1) + y * 3) & 15);
                WritePixel(&t, x, y);
            }
        WaitBlit();
        for (lay = 0; lay < (inter ? 2 : 1); lay++) {
            ULONG size = row * DEPTH * (H + 1);
            if (!(mask = AllocMem(size, MEMF_CHIP | MEMF_CLEAR))) { failed++; continue; }
            for (y = 0; y < H; y++)
                for (p = 0; p < (lay ? DEPTH : 1); p++)
                    for (x = 0; x < (WORD)row; x++)
                        mask[(lay ? (ULONG)y * full + p * row : (ULONG)y * row) + x] =
                            (UBYTE)(0xf3 >> (y & 3)) ^ (UBYTE)(x * 0x11);
            if (args[2] && !k)
                for (c = 0; c < 256; c += 16) {
                    LONG a = truth(scr[0], bm, mask, c), b = truth(scr[2], bm, mask, c);
                    /* C0: PrismRTG leaves the surroundings alone; an inverted
                     * screen is inverted colours on a direct colour one */
                    BOOL own = c == 0xc0 ? b == 0xca : direct && ((c >> 6) == 1 || ((c >> 4) & 3) == 1);
                    if (!own) {
                        checks++;
                        if (a != b) failed++;
                    }
                    printf("    minterm %02x: chipset %02lx, board %02lx  %s\n", c, (unsigned long)(a & 0xffff),
                           (unsigned long)(b & 0xffff), a == b ? "ok" : own ? "(differs on purpose)" : "FAILED");
                }
            for (c = 0; c < (int)(sizeof(cases) / sizeof(cases[0])); c++) {
                LONG d0, d1;
                for (x = 0; x < 3; x++)
                    run(scr[x], bm, mask, cases[c].mt, cases[c].sx, cases[c].sy, cases[c].dx,
                        cases[c].w, cases[c].h, got[x]);
                d0 = differ(got[0], got[2]);
                d1 = differ(got[1], got[2]);
                checks++;
                if (d0) failed++;
                printf("    mask by %s, minterm %02x, %dx%d from %d,%d: %ld pixels differ (%ld from the interleaved screen)  %s\n",
                       lay ? "planes" : "rows  ", cases[c].mt, cases[c].w, cases[c].h, cases[c].sx, cases[c].sy,
                       (long)d0, (long)d1, d0 ? "FAILED" : "ok");
                if (args[1] && (d0 || d1)) {
                    show("chipset", got[0]);
                    show("chipset, interleaved", got[1]);
                    show("board", got[2]);
                }
            }
            WaitBlit();
            FreeMem(mask, size);
        }
        {
            static UBYTE chip[W / 8 * DEPTH * H + 2 * GUARD], fast[W / 8 * DEPTH * H + 2 * GUARD];
            if (drawn(MEMF_CHIP, bm, chip) > 0 && drawn(MEMF_FAST, bm, fast) > 0) {
                LONG n = 0, i;
                for (i = 0; i < (LONG)sizeof(chip); i++) n += chip[i] != fast[i];
                checks++;
                if (n) failed++;
                printf("    drawn in fast RAM, interleaved: %ld bytes differ from chip RAM  %s\n", (long)n, n ? "FAILED" : "ok");
            }
        }
        FreeBitMap(own);
    }
out:
    for (k = 0; k < 3; k++)
        if (scr[k]) CloseScreen(scr[k]);
    FreeArgs(ra);
    printf("maskcheck: %d of %d checks failed\n", failed, checks);
    return failed ? 5 : 0;
}
