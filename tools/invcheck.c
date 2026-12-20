/* SPDX-License-Identifier: GPL-3.0-only */
/* Copyright (C) 2026 Laine Jones */
/* invcheck [DEPTH=n] : InvertPixelArray on a screen of each depth (8, 16,
 * 24, 32, or the one given). A pattern is written, rectangles at odd
 * positions and sizes are inverted, and the screen is read back: every
 * pixel inside must be the old one with all colour bits flipped (8 bits:
 * the pen), every pixel outside unchanged. On a card with a rop the
 * rectangles are inverted on the card (minterm 0x50), smaller ones than
 * 64 pixels by the CPU - both are checked.
 * Returns 0 when all is right, 10 otherwise. */
#include <exec/types.h>
#include <exec/memory.h>
#include <dos/rdargs.h>
#include <intuition/intuition.h>
#include <cybergraphx/cybergraphics.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/cybergraphics.h>
#include <stdio.h>
#include <string.h>

struct Library *CyberGfxBase;

#define W 320
#define H 200

static ULONG *img, *before, *after;
static UBYTE *pen0, *pen1;

static const struct { WORD x, y, w, h; } rects[] = {
    { 3, 5, 201, 97 }, { 100, 50, 119, 131 }, { 1, 150, 7, 9 }, { 250, 3, 1, 190 },
    { 7, 190, 300, 1 }, { 301, 101, 19, 99 }, { 0, 0, 320, 200 },
};
#define NRECT (sizeof(rects) / sizeof(rects[0]))

static LONG check(LONG depth)
{
    struct Screen *s;
    struct Window *w = NULL;
    struct RastPort *rp;
    ULONG id = BestCModeIDTags(CYBRBIDTG_Depth, depth, CYBRBIDTG_NominalWidth, 640,
                               CYBRBIDTG_NominalHeight, 480, TAG_DONE);
    LONG bad = 0, k, i;
    ULONG r;

    if (id == INVALID_ID) { printf("invcheck: no %ld-bit mode - skipped\n", (long)depth); return 0; }
    s = OpenScreenTags(NULL, SA_DisplayID, id, SA_Depth, depth, SA_Width, 640, SA_Height, 480,
                       SA_Quiet, TRUE, SA_ShowTitle, FALSE, TAG_DONE);
    if (!s) { printf("invcheck: can't open mode $%08lx\n", (unsigned long)id); return 1; }
    w = OpenWindowTags(NULL, WA_CustomScreen, (ULONG)s, WA_Left, 11, WA_Top, 7, WA_Width, W,
                       WA_Height, H, WA_Borderless, TRUE, WA_SmartRefresh, TRUE, TAG_DONE);
    if (!w || GetCyberMapAttr(w->RPort->BitMap, CYBRMATTR_DEPTH) != depth) {
        printf("invcheck: no %ld-bit mode - skipped\n", (long)depth);
        goto out;
    }
    rp = w->RPort;
    for (r = 0; r < NRECT; r++) {
        LONG wrong = 0, x, y;
        if (depth == 8) {
            for (i = 0; i < W * H; i++) pen0[i] = (UBYTE)(i * 7 + (i >> 8) * 13 + r);
            WritePixelArray(pen0, 0, 0, W, rp, 0, 0, W, H, RECTFMT_LUT8);
            ReadPixelArray(pen0, 0, 0, W, rp, 0, 0, W, H, RECTFMT_LUT8);
        } else {
            for (i = 0; i < W * H; i++) img[i] = ((ULONG)i * 0x010305UL + r * 0x111111UL) & 0xffffff;
            WritePixelArray(img, 0, 0, W * 4, rp, 0, 0, W, H, RECTFMT_ARGB);
            ReadPixelArray(before, 0, 0, W * 4, rp, 0, 0, W, H, RECTFMT_ARGB);
        }
        InvertPixelArray(rp, rects[r].x, rects[r].y, rects[r].w, rects[r].h);
        if (depth == 8) ReadPixelArray(pen1, 0, 0, W, rp, 0, 0, W, H, RECTFMT_LUT8);
        else            ReadPixelArray(after, 0, 0, W * 4, rp, 0, 0, W, H, RECTFMT_ARGB);
        for (y = 0; y < H; y++) for (x = 0; x < W; x++) {
            BOOL in = x >= rects[r].x && x < rects[r].x + rects[r].w &&
                      y >= rects[r].y && y < rects[r].y + rects[r].h;
            i = y * W + x;
            if (depth == 8) { if (pen1[i] != (UBYTE)(in ? ~pen0[i] : pen0[i])) wrong++; }
            else if ((after[i] & 0xffffff) != ((in ? ~before[i] : before[i]) & 0xffffff)) wrong++;
        }
        printf("  %2ld bits, %3dx%-3d at %3d,%-3d: %ld wrong\n", (long)depth, rects[r].w, rects[r].h,
               rects[r].x, rects[r].y, (long)wrong);
        bad += wrong;
    }
    k = 0; (void)k;
out:
    if (w) CloseWindow(w);
    CloseScreen(s);
    return bad;
}

int main(void)
{
    static const LONG depths[] = { 8, 16, 24, 32 };
    LONG args[1] = { 0 }, bad = 0, k;
    struct RDArgs *ra;
    int rc = 20;

    if (!(ra = ReadArgs("DEPTH/K/N", args, NULL))) { PrintFault(IoErr(), "invcheck"); return 20; }
    if (!(CyberGfxBase = OpenLibrary("cybergraphics.library", 41))) { puts("invcheck: no cybergraphics.library"); goto out; }
    img = AllocVec(W * H * 4, MEMF_ANY); before = AllocVec(W * H * 4, MEMF_ANY); after = AllocVec(W * H * 4, MEMF_ANY);
    pen0 = AllocVec(W * H, MEMF_ANY); pen1 = AllocVec(W * H, MEMF_ANY);
    if (!img || !before || !after || !pen0 || !pen1) goto out;
    if (args[0]) bad = check(*(LONG *)args[0]);
    else for (k = 0; k < 4; k++) bad += check(depths[k]);
    if (bad) printf("invcheck: %ld WRONG pixels\n", (long)bad);
    else puts("invcheck: all right");
    rc = bad ? 10 : 0;
out:
    FreeVec(img); FreeVec(before); FreeVec(after); FreeVec(pen0); FreeVec(pen1);
    if (CyberGfxBase) CloseLibrary(CyberGfxBase);
    FreeArgs(ra);
    return rc;
}
