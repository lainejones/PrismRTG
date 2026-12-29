/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/* chipplane.c - what PrismRTG's bitmaps cost in chip RAM and time (issue #88),
 * and that bitmaps which share a chip plane stay apart.
 *
 *   chipplane MODEID=$7A000102
 *
 * Opens a screen of that mode and makes bitmaps with it as their friend.
 * Prints a line per check and "chipplane: N of M checks failed". */
#include <exec/types.h>
#include <exec/memory.h>
#include <devices/timer.h>
#include <graphics/gfx.h>
#include <graphics/displayinfo.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/timer.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Device *TimerBase;
static int checks, failed;

static void check(BOOL ok, const char *what)
{
    checks++;
    if (!ok) failed++;
    printf("  %-58s %s\n", what, ok ? "ok" : "FAILED");
}

static ULONG chip(void)
{
    return AvailMem(MEMF_CHIP);
}

/* microseconds for an AllocBitMap + FreeBitMap pair, the fastest of eight */
static ULONG pair_us(UWORD w, UWORD h, UBYTE depth, struct BitMap *f)
{
    struct EClockVal a, b;
    ULONG best = ~0UL, hz = 1, i;

    for (i = 0; i < 8; i++) {
        struct BitMap *bm;
        hz = ReadEClock(&a);
        bm = AllocBitMap(w, h, depth, 0, f);
        ReadEClock(&b);
        if (!bm) return 0;
        FreeBitMap(bm);
        if (b.ev_lo - a.ev_lo < best) best = b.ev_lo - a.ev_lo;
    }
    return best * 1000 / (hz / 1000);
}

#define N 6
static const UWORD sizes[N][2] = { {64, 32}, {320, 200}, {17, 300}, {640, 100}, {333, 77}, {8, 8} };

static void apart(struct BitMap *f, UBYTE depth)
{
    struct BitMap *bm[N];
    struct RastPort rp;
    int i, bad = 0, wide = 0, got = 0;

    memset(bm, 0, sizeof(bm));
    InitRastPort(&rp);
    for (i = 0; i < N; i++) {
        if (!(bm[i] = AllocBitMap(sizes[i][0], sizes[i][1], depth, 0, f))) continue;
        got++;
        if (GetBitMapAttr(bm[i], BMA_WIDTH) != ((sizes[i][0] + 15UL) & ~15UL)) {
            wide++;
            printf("    %u wide: BMA_WIDTH %u\n", sizes[i][0], GetBitMapAttr(bm[i], BMA_WIDTH));
        }
        rp.BitMap = bm[i];
        SetAPen(&rp, i & 3);
        RectFill(&rp, 0, 0, sizes[i][0] - 1, sizes[i][1] - 1);
        SetAPen(&rp, (i + 1) & 3);
        RectFill(&rp, 1, 1, 3, 3);
    }
    check(got == N, "bitmaps of six sizes");
    check(!wide, "their widths, rounded up to 16");
    for (i = 0; i < N; i++) {
        if (!bm[i]) continue;
        rp.BitMap = bm[i];
        if (ReadPixel(&rp, 0, 0) != (ULONG)(i & 3) || ReadPixel(&rp, 2, 2) != (ULONG)((i + 1) & 3) ||
            ReadPixel(&rp, sizes[i][0] - 1, sizes[i][1] - 1) != (ULONG)(i & 3))
            bad++;
    }
    check(!bad, "each still has its own picture");
    /* from the first out: planes go while the later ones are in use */
    for (i = 0; i < N; i += 2) if (bm[i]) { FreeBitMap(bm[i]); bm[i] = NULL; }
    for (i = 1, bad = 0; i < N; i += 2) {
        if (!bm[i]) continue;
        rp.BitMap = bm[i];
        if (ReadPixel(&rp, 0, 0) != (ULONG)(i & 3) || ReadPixel(&rp, 2, 2) != (ULONG)((i + 1) & 3)) bad++;
    }
    check(!bad, "and with every second one freed");
    for (i = 0; i < N; i++) if (bm[i]) FreeBitMap(bm[i]);
}

int main(void)
{
    LONG a[1] = { 0 };
    struct RDArgs *rd = ReadArgs("MODEID/K", a, NULL);
    struct timerequest tr;
    struct Screen *s, *s2;
    struct BitMap *f, *b1, *b2;
    ULONG id, c0, c1, c2, one, two, us;
    UWORD w, h;
    UBYTE depth;

    if (!rd || !a[0]) { printf("chipplane MODEID=$xxxxxxxx\n"); return 10; }
    id = strtoul((char *)a[0] + (*(char *)a[0] == '$'), NULL, 16);
    FreeArgs(rd);
    memset(&tr, 0, sizeof(tr));
    if (OpenDevice("timer.device", UNIT_ECLOCK, (struct IORequest *)&tr, 0)) return 20;
    TimerBase = tr.tr_node.io_Device;

    c0 = chip();
    s = OpenScreenTags(NULL, SA_DisplayID, id, SA_Depth, 8, SA_Title, (ULONG)"chipplane", SA_Quiet, TRUE, TAG_DONE);
    if (!s) { printf("chipplane: no screen in $%08x\n", id); CloseDevice((struct IORequest *)&tr); return 5; }
    c1 = chip();
    f = s->RastPort.BitMap;
    w = s->Width; h = s->Height;
    depth = GetBitMapAttr(f, BMA_DEPTH);
    if (depth > 8) depth = 8;
    printf("mode $%08x %ux%u: first screen %d bytes of chip RAM\n", id, w, h, (int)(c0 - c1));

    s2 = OpenScreenTags(NULL, SA_DisplayID, id, SA_Depth, 8, SA_Title, (ULONG)"chipplane 2", SA_Quiet, TRUE, TAG_DONE);
    c2 = chip();
    printf("  second screen %d bytes\n", s2 ? (int)(c1 - c2) : -1);
    check(s2 && c1 - c2 < 16384, "a second screen needs under 16 KB of chip RAM");
    if (s2) CloseScreen(s2);

    c1 = chip();
    b1 = AllocBitMap(w, h, depth, 0, f);
    c2 = chip(); one = c1 - c2;
    b2 = AllocBitMap(w, h, depth, 0, f);
    two = c2 - chip();
    printf("  bitmaps like the screen: %u and %u bytes\n", one, two);
    check(b1 && b2 && one < 4096 && two < 4096, "bitmaps like the screen need under 4 KB of it");
    if (b1) FreeBitMap(b1);
    if (b2) FreeBitMap(b2);
    us = pair_us(w, h, depth, f);
    printf("  AllocBitMap %ux%u: %u.%02u ms\n", w, h, us / 1000, us % 1000 / 10);
    us = pair_us(w / 2, h / 2, depth, f);
    printf("  AllocBitMap %ux%u: %u.%02u ms\n", w / 2, h / 2, us / 1000, us % 1000 / 10);
    us = pair_us(64, 32, depth, f);
    printf("  AllocBitMap 64x32: %u.%02u ms\n", us / 1000, us % 1000 / 10);

    apart(f, depth);
    /* larger than every screen: a plane of its own, gone with it */
    c1 = chip();
    b1 = AllocBitMap(w * 2, h, depth, 0, f);
    c2 = chip();
    if (b1) FreeBitMap(b1);
    printf("  %ux%u: %d bytes\n", w * 2, h, (int)(c1 - c2));
    check(chip() == c1, "all of its chip RAM back after a larger bitmap");
    CloseScreen(s);
    Delay(10);
    c1 = chip();
    printf("  after closing: %d bytes fewer than before\n", (int)(c0 - c1));
    check(c1 + 4096 >= c0, "and after the screen closed");
    CloseDevice((struct IORequest *)&tr);
    printf("chipplane: %d of %d checks failed\n", failed, checks);
    return failed ? 5 : 0;
}
