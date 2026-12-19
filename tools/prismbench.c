/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * PrismBench - time the graphics.library calls Workbench leans on, on a
 * screen in a given mode (Prism or native), for before/after comparisons.
 *
 *   PrismBench [MODEID=$7A000001] [DEPTH=8]
 *
 * Opens a screen with a window, runs each test for about a second and
 * prints operations per second (EClock-timed).
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <devices/timer.h>
#include <graphics/gfx.h>
#include <graphics/displayinfo.h>
#include <intuition/intuition.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <graphics/gfxmacros.h>
#include <proto/intuition.h>
#include <proto/timer.h>
#include <stdio.h>
#include <stdlib.h>
#include "prism.h"

struct GfxBase *GfxBase;
struct IntuitionBase *IntuitionBase;
struct Device *TimerBase;

static const char version[] __attribute__((used)) = "$VER: PrismBench " PRISM_RELEASE " (" PRISM_RELDATE ")";

#define TEMPLATE "MODEID/K,DEPTH/K/N,LIST/S"

static struct timerequest tr;
static const struct TextAttr topaz8 ={ (STRPTR)"topaz.font", 8, FS_NORMAL, FPF_ROMFONT };

typedef void (*testfn)(struct RastPort *rp, LONG i);

static void t_fill(struct RastPort *rp, LONG i)
{
    SetAPen(rp, (i & 7) + 1);
    RectFill(rp, 10, 20, 109, 119);
}

static const char line[] = "The quick brown fox jumps over the lazy dog";

/* RectFill with an area pattern (P96Speed's "RectFill() Pattern"): 2 and
 * 8 rows, at an x that is not a multiple of 16 */
static UWORD fillPat[8] = { 0xaaaa, 0x5555, 0xf0f0, 0x0f0f, 0xff00, 0x00ff, 0x8421, 0x1248 };
static void t_fill_pat(struct RastPort *rp, LONG i)
{
    SetAPen(rp, (i & 7) + 1); SetBPen(rp, 0); SetDrMd(rp, JAM2);
    SetAfPt(rp, fillPat, 1);
    RectFill(rp, 13, 20, 112, 119);
    SetAfPt(rp, NULL, 0);
}
static void t_fill_pat8(struct RastPort *rp, LONG i)
{
    SetAPen(rp, (i & 7) + 1); SetDrMd(rp, JAM1);
    SetAfPt(rp, fillPat, 3);
    RectFill(rp, 13, 20, 112, 119);
    SetAfPt(rp, NULL, 0);
}
static void t_fill_pat_big(struct RastPort *rp, LONG i)
{
    SetAPen(rp, (i & 7) + 1); SetBPen(rp, 0); SetDrMd(rp, JAM2);
    SetAfPt(rp, fillPat, 1);
    RectFill(rp, 5, 20, 324, 259);
    SetAfPt(rp, NULL, 0);
}
static void t_fill_pat_small(struct RastPort *rp, LONG i)
{
    SetAPen(rp, (i & 7) + 1); SetBPen(rp, 0); SetDrMd(rp, JAM2);
    SetAfPt(rp, fillPat, 1);
    RectFill(rp, 421 + (i & 7) * 16, 20, 452 + (i & 7) * 16, 51);
    SetAfPt(rp, NULL, 0);
}

static void t_text1(struct RastPort *rp, LONG i)
{
    SetDrMd(rp, JAM1); SetAPen(rp, 1);
    Move(rp, 10, 140 + (i & 7) * 8);
    Text(rp, line, 40);
}

static void t_text2(struct RastPort *rp, LONG i)
{
    SetDrMd(rp, JAM2); SetAPen(rp, 2); SetBPen(rp, 3);
    Move(rp, 10, 140 + (i & 7) * 8);
    Text(rp, line, 40);
}

static void t_copy(struct RastPort *rp, LONG i)
{
    ClipBlit(rp, 10, 20, rp, 150 + (i & 3), 20, 200, 100, 0xc0);
}

static void t_scroll(struct RastPort *rp, LONG i)
{
    ScrollRaster(rp, 0, 8, 10, 130, 409, 229);
}

static void t_lines(struct RastPort *rp, LONG i)
{
    SetAPen(rp, (i & 3) + 1);
    Move(rp, 10, 240);
    Draw(rp, 400, 240 + (i & 63));
}

static void t_pixels(struct RastPort *rp, LONG i)
{
    SetAPen(rp, i & 3);
    WritePixel(rp, 10 + (i & 255), 300 + ((i >> 8) & 31));
}

/* micro-tests: what the pieces of a small call cost */
static void t_setapen(struct RastPort *rp, LONG i)
{
    SetAPen(rp, i & 3);
}

static void t_pixel_only(struct RastPort *rp, LONG i)
{
    WritePixel(rp, 10 + (i & 255), 300 + ((i >> 8) & 31));
}

static void t_locklayer(struct RastPort *rp, LONG i)
{
    if (rp->Layer) {
        LockLayerRom(rp->Layer);
        UnlockLayerRom(rp->Layer);
    }
}

static void t_readpixel(struct RastPort *rp, LONG i)
{
    ReadPixel(rp, 10 + (i & 255), 300 + ((i >> 8) & 31));
}

static void t_line_flat(struct RastPort *rp, LONG i)
{
    Move(rp, 10, 240);
    Draw(rp, 400, 242);
}

static void t_line_steep(struct RastPort *rp, LONG i)
{
    Move(rp, 10, 240);
    Draw(rp, 400, 300);
}

static void t_line_vert(struct RastPort *rp, LONG i)
{
    Move(rp, 10, 240);
    Draw(rp, 40, 340);
}

static void t_move(struct RastPort *rp, LONG i)
{
    Move(rp, 10, 240);
}

static void t_fill_small(struct RastPort *rp, LONG i)
{
    SetAPen(rp, (i & 7) + 1);
    RectFill(rp, 420 + (i & 15) * 8, 20, 427 + (i & 15) * 8, 27);
}

static void t_text_short(struct RastPort *rp, LONG i)
{
    SetDrMd(rp, JAM2); SetAPen(rp, 1); SetBPen(rp, 0);
    Move(rp, 420, 50 + (i & 7) * 8);
    Text(rp, line, 4);
}

/* 64x32 icon-sized images: a planar 8-plane one (icons, gadget imagery)
 * and one made with the screen as friend (chunky on a Prism screen) */
/* a filled ellipse and a filled triangle: AreaEnd -> BltPattern with a mask */
static void t_area(struct RastPort *rp, LONG i)
{
    SetAPen(rp, 1 + (i & 7));
    AreaEllipse(rp, 150, 150, 100, 70);
    AreaEnd(rp);
    AreaMove(rp, 300, 100);
    AreaDraw(rp, 500, 180);
    AreaDraw(rp, 340, 260);
    AreaEnd(rp);
}

static struct BitMap *planarBM, *friendBM;

/* BitMapScale (P96Speed's "BitMapScaling()"): 32x32 of a friend bitmap to
 * 128x128 in the screen's bitmap, inside the window */
static struct Window *scaleWin;
static void t_scale(struct RastPort *rp, LONG i)
{
    struct BitScaleArgs a;
    (void)rp;
    memset(&a, 0, sizeof a);
    a.bsa_SrcX = i & 31; a.bsa_SrcWidth = 32; a.bsa_SrcHeight = 32;
    a.bsa_XSrcFactor = a.bsa_YSrcFactor = 32; a.bsa_XDestFactor = a.bsa_YDestFactor = 128;
    a.bsa_DestX = scaleWin->LeftEdge + scaleWin->BorderLeft + 10 + (i & 3);
    a.bsa_DestY = scaleWin->TopEdge + scaleWin->BorderTop + 20;
    a.bsa_SrcBitMap = friendBM; a.bsa_DestBitMap = scaleWin->RPort->BitMap;
    BitMapScale(&a);
}

/* the nearest source pixel, as graphics.library's ScalerDiv rounds */
static LONG scale_ref(LONG i, LONG sf, LONG df)
{
    return (i * sf + (sf < df ? (sf - 1) / 2 : df / 2)) / df;
}

static void t_blit_planar(struct RastPort *rp, LONG i)
{
    BltBitMapRastPort(planarBM, 0, 0, rp, 420 + (i & 3) * 4, 120, 64, 32, 0xc0);
}

static void t_blit_friend(struct RastPort *rp, LONG i)
{
    BltBitMapRastPort(friendBM, 0, 0, rp, 420 + (i & 3) * 4, 170, 64, 32, 0xc0);
}

/* the same images through an icon-shaped mask (BltMaskBitMapRastPort, as
 * Workbench draws icons): a drawer - a tab with a slanted edge on a body
 * with rounded corners, so both uneven edges and runs of equal rows */
static PLANEPTR maskPl;

static BOOL in_icon(LONG x, LONG y)
{
    if (y < 6)
        return x >= 5 && x < 24 + y;               /* the tab */
    if (y == 6 || y == 31)
        return x >= 2 && x < 62;                   /* rounded corners */
    if (y == 7 || y == 30)
        return x >= 1 && x < 63;
    return x < 64;
}

static void make_mask(void)
{
    LONG x, y;
    for (y = 0; y < 32; y++)
        for (x = 0; x < 64; x++) {
            UBYTE bit = 0x80 >> (x & 7);
            if (in_icon(x, y))
                maskPl[y * 8 + (x >> 3)] |= bit;
            else
                maskPl[y * 8 + (x >> 3)] &= ~bit;
        }
}

static BOOL mask_at(LONG x, LONG y)
{
    return (maskPl[y * 8 + (x >> 3)] & (0x80 >> (x & 7))) != 0;
}

/* One masked-blit case for the exactness check: paint a patterned
 * background over the area (ax, ay, aw x ah in rp), blit src (sx, sy, w x h)
 * through mask (mbpr bytes a row) to (dx, dy) with the rp's write mask
 * wmask (8-bit screens only: deeper ones ignore it, as 1.1 did), then read
 * every pixel of the area back. srcpen(x, y) gives the source's pen. Only
 * pixels inside 0..rw-1, 0..rh-1 of the rp are looked at (an area partly
 * off the window). Returns the number wrong; *n counts the pixels. */
static LONG masked_case(struct RastPort *rp, LONG rw, LONG rh, const char *name, struct BitMap *src,
                        LONG (*srcpen)(LONG, LONG), LONG sx, LONG sy, LONG dx, LONG dy, LONG w, LONG h,
                        PLANEPTR mask, LONG mbpr, UBYTE wmask, BOOL deep, LONG ax, LONG ay, LONG aw,
                        LONG ah, LONG *n)
{
    LONG x, y, bad = 0;
    SetWriteMask(rp, 0xff);
    for (y = ay; y < ay + ah; y++)
        for (x = ax; x < ax + aw; x++)
            if (x >= 0 && y >= 0 && x < rw && y < rh) {
                SetAPen(rp, (x * 3 + y * 5) & 255);
                WritePixel(rp, x, y);
            }
    SetWriteMask(rp, wmask);
    BltMaskBitMapRastPort(src, sx, sy, rp, dx, dy, w, h, 0xe0, mask);
    WaitBlit();
    SetWriteMask(rp, 0xff);
    for (y = ay; y < ay + ah; y++)
        for (x = ax; x < ax + aw; x++) {
            LONG want = (x * 3 + y * 5) & 255, got, mx = x - dx + sx, my = y - dy + sy;
            if (x < 0 || y < 0 || x >= rw || y >= rh)
                continue;
            if (x >= dx && x < dx + w && y >= dy && y < dy + h &&
                (mask[my * mbpr + (mx >> 3)] & (0x80 >> (mx & 7)))) {
                LONG s = srcpen(mx, my);
                want = deep ? s : ((want & ~wmask) | (s & wmask)) & 255;
            }
            got = ReadPixel(rp, x, y);
            (*n)++;
            if (got != want && bad++ < 2)
                printf("  masked %s WRONG at %ld,%ld: %ld, want %ld\n", name, (long)x, (long)y,
                       (long)got, (long)want);
        }
    return bad;
}

static LONG pen_friend(LONG x, LONG y) { return (x * 11 + y * 29) & 255; }
static LONG pen_other(LONG x, LONG y) { return (x * 13 + y * 17 + 5) & 255; }
static LONG pen_planar(LONG x, LONG y) { return (x * 7 + y * 37) & 255; }

static void t_mask_planar(struct RastPort *rp, LONG i)
{
    BltMaskBitMapRastPort(planarBM, 0, 0, rp, 420 + (i & 3) * 4, 120, 64, 32, 0xe0, maskPl);
}

static void t_mask_friend(struct RastPort *rp, LONG i)
{
    BltMaskBitMapRastPort(friendBM, 0, 0, rp, 420 + (i & 3) * 4, 170, 64, 32, 0xe0, maskPl);
}

/* Time in EClock ticks, integer only: the clock is read once per 8 calls
 * and no floating point runs inside the loop. (The first version did
 * soft-float maths after every call, which on an FPU-less 68030 cost more
 * than most of the calls it timed and flattened every comparison.) */
static void run(const char *name, testfn fn, struct RastPort *rp, const char *unit, LONG per)
{
    struct EClockVal ev;
    ULONG f = ReadEClock(&ev), t0 = ev.ev_lo, el;
    LONG n = 0;
    double rate;
    do {
        fn(rp, n); fn(rp, n + 1); fn(rp, n + 2); fn(rp, n + 3);
        fn(rp, n + 4); fn(rp, n + 5); fn(rp, n + 6); fn(rp, n + 7);
        n += 8;
        WaitBlit();
        ReadEClock(&ev);
        el = ev.ev_lo - t0;
    } while (el < f);
    rate = (double)n * f / el;
    printf("  %-22s %8.1f /s  (%.0f %s/s)\n", name, rate, rate * per, unit);
}

int main(void)
{
    LONG args[3] = { 0 };
    struct RDArgs *rda;
    struct Screen *s = NULL;
    struct Window *w = NULL;
    struct MsgPort *mp = NULL;
    ULONG id = 0x7A000001;
    LONG depth = 8;
    int rc = 20;

    if (!(rda = ReadArgs(TEMPLATE, args, NULL))) {
        PrintFault(IoErr(), "PrismBench");
        return 20;
    }
    if (args[0]) {
        const char *p = (const char *)args[0];
        if (*p == '$') p++;
        id = strtoul(p, NULL, 16);
    }
    if (args[1]) depth = *(LONG *)args[1];

    GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 39);
    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    if (!GfxBase || !IntuitionBase) goto out;
    if (args[2]) {
        /* every display mode 640 wide or more: name, size, deepest depth,
         * so other RTG systems' ModeIDs can be benchmarked too */
        ULONG mid = INVALID_ID;
        struct NameInfo ni;
        struct DimensionInfo dm;
        while ((mid = NextDisplayInfo(mid)) != INVALID_ID) {
            ni.Name[0] = 0;
            GetDisplayInfoData(NULL, (UBYTE *)&ni, sizeof(ni), DTAG_NAME, mid);
            if (!GetDisplayInfoData(NULL, (UBYTE *)&dm, sizeof(dm), DTAG_DIMS, mid) ||
                dm.Nominal.MaxX + 1 < 640 || ModeNotAvailable(mid))
                continue;
            printf("  $%08lx %-32s %dx%d depth %u\n", (unsigned long)mid, (char *)ni.Name,
                   dm.Nominal.MaxX + 1, dm.Nominal.MaxY + 1, dm.MaxDepth);
        }
        rc = 0;
        goto out;
    }
    if (!(mp = CreateMsgPort())) goto out;
    tr.tr_node.io_Message.mn_ReplyPort = mp;
    if (OpenDevice(TIMERNAME, UNIT_ECLOCK, (struct IORequest *)&tr, 0)) goto out;
    TimerBase = tr.tr_node.io_Device;

    /* topaz 8 from ROM, not the default font from Font prefs: the text
     * tests time the same font on every machine */
    s = OpenScreenTags(NULL, SA_DisplayID, id, SA_Depth, depth, SA_Width, 640, SA_Height, 400,
                       SA_Font, (ULONG)&topaz8,
                       SA_Title, (ULONG)"PrismBench", SA_Pens, (ULONG)"\xff\xff", TAG_DONE);
    if (!s) { printf("PrismBench: can't open mode $%08lx\n", (unsigned long)id); goto out; }
    w = OpenWindowTags(NULL, WA_CustomScreen, (ULONG)s, WA_Left, 0, WA_Top, 12,
                       WA_Width, 620, WA_Height, 380, WA_Flags, WFLG_SMART_REFRESH |
                       WFLG_BORDERLESS, TAG_DONE);
    if (!w) goto out;

    printf("PrismBench: mode $%08lx, depth %ld\n", (unsigned long)id, (long)depth);
    run("RectFill 100x100", t_fill, w->RPort, "Kpix", 10);
    run("Text JAM1 40 chars", t_text1, w->RPort, "chars", 40);
    run("Text JAM2 40 chars", t_text2, w->RPort, "chars", 40);
    run("ClipBlit 200x100", t_copy, w->RPort, "Kpix", 20);
    run("ScrollRaster 400x100", t_scroll, w->RPort, "Kpix", 40);
    run("Draw ~390 px line", t_lines, w->RPort, "lines", 1);
    run("WritePixel", t_pixels, w->RPort, "pix", 1);
    run("RectFill 8x8", t_fill_small, w->RPort, "Kpix", 0);
    run("RectFill 100x100 pat 2", t_fill_pat, w->RPort, "Kpix", 10);
    run("RectFill 100x100 pat 8", t_fill_pat8, w->RPort, "Kpix", 10);
    run("RectFill 320x240 pat 2", t_fill_pat_big, w->RPort, "Kpix", 77);
    run("RectFill 32x32 pat 2", t_fill_pat_small, w->RPort, "Kpix", 1);
    run("  SetAPen alone", t_setapen, w->RPort, "calls", 1);
    run("  WritePixel, no SetAPen", t_pixel_only, w->RPort, "pix", 1);
    run("  ReadPixel", t_readpixel, w->RPort, "pix", 1);
    run("  LockLayerRom+Unlock", t_locklayer, w->RPort, "pairs", 1);
    run("  Move alone", t_move, w->RPort, "calls", 1);
    run("  Line 390x2 (3 runs)", t_line_flat, w->RPort, "lines", 1);
    run("  Line 390x60 (61 runs)", t_line_steep, w->RPort, "lines", 1);
    run("  Line 30x100 (steep)", t_line_vert, w->RPort, "lines", 1);
    run("Text JAM2 4 chars", t_text_short, w->RPort, "chars", 4);
    {
        static UBYTE abuf[5 * 16];
        static struct AreaInfo ai;
        static struct TmpRas trs;
        PLANEPTR ras = AllocRaster(640, 400);
        if (ras) {
            InitArea(&ai, abuf, 16);
            InitTmpRas(&trs, ras, RASSIZE(640, 400));
            w->RPort->AreaInfo = &ai;
            w->RPort->TmpRas = &trs;
            run("Area ellipse + triangle", t_area, w->RPort, "pairs", 1);
            if (depth == 8) {
                /* exactness against graphics.library's own fill in a planar
                 * bitmap, solid and JAM2, at an odd x offset */
                struct BitMap *ab = AllocBitMap(160, 100, 8, BMF_CLEAR, NULL);
                if (ab) {
                    static UBYTE abuf2[5 * 16];
                    static struct AreaInfo ai2;
                    static struct TmpRas trs2;
                    PLANEPTR ras2 = AllocRaster(160, 100);
                    struct RastPort arp, *both[2];
                    LONG k, x, y, bad = 0;
                    InitRastPort(&arp);
                    arp.BitMap = ab;
                    both[0] = &arp;
                    both[1] = w->RPort;
                    if (ras2) {
                        InitArea(&ai2, abuf2, 16);
                        InitTmpRas(&trs2, ras2, RASSIZE(160, 100));
                        arp.AreaInfo = &ai2;
                        arp.TmpRas = &trs2;
                        SetRast(w->RPort, 0);
                        for (k = 0; k < 2; k++) {
                            struct RastPort *q = both[k];
                            WORD ox = k ? 301 : 0, oy = k ? 200 : 0;
                            SetDrMd(q, JAM1); SetAPen(q, 4); SetOPen(q, 9);
                            AreaEllipse(q, ox + 50, oy + 40, 45, 30);
                            AreaEnd(q);
                            BNDRYOFF(q);
                            SetDrMd(q, JAM2); SetAPen(q, 200); SetBPen(q, 7);
                            AreaMove(q, ox + 90, oy + 5);
                            AreaDraw(q, ox + 155, oy + 60);
                            AreaDraw(q, ox + 70, oy + 95);
                            AreaEnd(q);
                            SetDrMd(q, JAM1);
                        }
                        WaitBlit();
                        for (y = 0; y < 100; y++)
                            for (x = 0; x < 160; x++) {
                                LONG a = ReadPixel(&arp, x, y), b = ReadPixel(w->RPort, 301 + x, 200 + y);
                                if (a != b && bad++ < 3)
                                    printf("  area WRONG at %ld,%ld: native %ld, screen %ld\n",
                                           (long)x, (long)y, (long)a, (long)b);
                            }
                        printf("  area check: %ld wrong of 16000\n", (long)bad);
                        FreeRaster(ras2, 160, 100);
                    }
                    FreeBitMap(ab);
                }
            }
            w->RPort->AreaInfo = NULL;
            w->RPort->TmpRas = NULL;
            SetDrMd(w->RPort, JAM2);              /* as the later checks expect */
            SetBPen(w->RPort, 0);
            FreeRaster(ras, 640, 400);
        }
    }
    planarBM = AllocBitMap(64, 32, 8, BMF_CLEAR, NULL);
    friendBM = AllocBitMap(64, 32, 8, BMF_CLEAR, w->RPort->BitMap);
    if (planarBM && friendBM) {
        struct RastPort brp;
        InitRastPort(&brp);
        brp.BitMap = planarBM;
        SetAPen(&brp, 5); RectFill(&brp, 4, 4, 59, 27);
        brp.BitMap = friendBM;
        SetAPen(&brp, 6); RectFill(&brp, 4, 4, 59, 27);
        WaitBlit();
        run("Blit planar 64x32", t_blit_planar, w->RPort, "Kpix", 2);
        run("Blit friend 64x32", t_blit_friend, w->RPort, "Kpix", 2);
        if ((maskPl = AllocRaster(64, 32))) {
            make_mask();
            run("Blit masked planar", t_mask_planar, w->RPort, "Kpix", 2);
            run("Blit masked friend", t_mask_friend, w->RPort, "Kpix", 2);
        }
        scaleWin = w;
        if (w->Width >= 150 && w->Height >= 160)
            run("BitMapScale 32x32 to 128x128", t_scale, w->RPort, "Kpix", 16);
        if (depth == 8 && s->ViewPort.ColorMap && s->ViewPort.ColorMap->Count >= 256) {
            /* exactness: every pen, blitted at odd x offsets, read back
             * (8-bit-deep screens only: a shallower native screen has
             * fewer colour registers than the test sets) */
            LONG x, y, dx, bad = 0, pen;
            /* 256 colours that stay distinct even in RGB565, so a 16/24-bit
             * screen's ReadPixel (colour back to pen) is exact */
            for (pen = 0; pen < 256; pen++)
                SetRGB32(&s->ViewPort, pen, (ULONG)((pen & 31) << 3) << 24,
                         (ULONG)((pen >> 5) << 5) << 24, 0x40000000);
            brp.BitMap = planarBM;
            for (y = 0; y < 32; y++)
                for (x = 0; x < 64; x++) {
                    SetAPen(&brp, (x * 7 + y * 37) & 255);
                    WritePixel(&brp, x, y);
                }
            for (dx = 0; dx < 4; dx++) {
                BltBitMapRastPort(planarBM, dx, 0, w->RPort, 421 + dx * 3, 220, 61, 32, 0xc0);
                WaitBlit();
                for (y = 0; y < 32; y++)
                    for (x = 0; x < 61; x++) {
                        pen = ReadPixel(w->RPort, 421 + dx * 3 + x, 220 + y);
                        if (pen != ((x + dx) * 7 + y * 37) % 256 && bad++ < 3)
                            printf("  planar blit WRONG at %ld,%ld (shift %ld): %ld\n",
                                   (long)x, (long)y, (long)dx, (long)pen);
                    }
            }
            /* and whole 32-pixel groups to an even address (the path that
             * converts straight into the bitmap) */
            BltBitMapRastPort(planarBM, 0, 0, w->RPort, 420, 260, 64, 32, 0xc0);
            WaitBlit();
            for (y = 0; y < 32; y++)
                for (x = 0; x < 64; x++) {
                    pen = ReadPixel(w->RPort, 420 + x, 260 + y);
                    if (pen != (x * 7 + y * 37) % 256 && bad++ < 3)
                        printf("  planar blit WRONG at %ld,%ld (aligned): %ld\n",
                               (long)x, (long)y, (long)pen);
                }
            printf("  planar blit check: %ld wrong of %ld\n", (long)bad, 4L * 61 * 32 + 64 * 32);

            /* the same from a bitmap made with the screen as friend: the
             * off-screen-to-window copy (on a board's bitmap-to-bitmap
             * blitter where it has one), at odd offsets and widths */
            bad = 0;
            brp.BitMap = friendBM;
            for (y = 0; y < 32; y++)
                for (x = 0; x < 64; x++) {
                    SetAPen(&brp, (x * 11 + y * 29) & 255);
                    WritePixel(&brp, x, y);
                }
            for (dx = 0; dx < 4; dx++) {
                BltBitMapRastPort(friendBM, dx, 0, w->RPort, 421 + dx * 3, 300, 61 - dx, 32, 0xc0);
                WaitBlit();
                for (y = 0; y < 32; y++)
                    for (x = 0; x < 61 - dx; x++) {
                        pen = ReadPixel(w->RPort, 421 + dx * 3 + x, 300 + y);
                        if (pen != ((x + dx) * 11 + y * 29) % 256 && bad++ < 3)
                            printf("  friend blit WRONG at %ld,%ld (offset %ld): %ld\n",
                                   (long)x, (long)y, (long)dx, (long)pen);
                    }
            }
            printf("  friend blit check: %ld wrong of %ld\n", (long)bad, 32L * (61 + 60 + 59 + 58));

            /* masked: both images through the mask at odd source and
             * destination offsets over a patterned background; where the
             * mask is clear the background must stay */
            if (maskPl) {
                LONG k, total = 0;
                bad = 0;
                for (k = 0; k < 2; k++)
                    for (dx = 0; dx < 4; dx++) {
                        LONG bx = 421, by = 340, ox = 2 + dx * 3, sw = 61 - dx;
                        for (y = 0; y < 32; y++)
                            for (x = 0; x < 72; x++) {
                                SetAPen(w->RPort, (x * 3 + y * 5) & 255);
                                WritePixel(w->RPort, bx + x, by + y);
                            }
                        BltMaskBitMapRastPort(k ? friendBM : planarBM, dx, 0, w->RPort, bx + ox, by,
                                              sw, 32, 0xe0, maskPl);
                        WaitBlit();
                        for (y = 0; y < 32; y++)
                            for (x = 0; x < 72; x++, total++) {
                                LONG sx = x - ox + dx, want = (x * 3 + y * 5) & 255;
                                if (x >= ox && x < ox + sw && mask_at(sx, y))
                                    want = k ? (sx * 11 + y * 29) & 255 : (sx * 7 + y * 37) & 255;
                                pen = ReadPixel(w->RPort, bx + x, by + y);
                                if (pen != want && bad++ < 3)
                                    printf("  masked blit WRONG at %ld,%ld (%s, offset %ld): %ld, want %ld\n",
                                           (long)x, (long)y, k ? "friend" : "planar", (long)dx,
                                           (long)pen, (long)want);
                            }
                    }
                printf("  masked blit check: %ld wrong of %ld\n", (long)bad, (long)total);

                /* the harder cases (the 1.2 beta 1 review's list): a source of
                 * another width, one in fast RAM, a write mask, the window's
                 * edges, and an obscured window */
                {
                    struct RastPort *rp = w->RPort, srp;
                    LONG rw = w->Width, rh = w->Height, n = 0, k2 = 0;
                    BOOL deep = GetBitMapAttr(rp->BitMap, BMA_DEPTH) > 8;
                    struct BitMap *odd = AllocBitMap(40, 20, 8, BMF_CLEAR, NULL);
                    struct BitMap *fast = AllocBitMap(64, 32, 8, 0x80, rp->BitMap);   /* LUT8: fast RAM */
                    /* the mask has the source plane's row size, as graphics.library's own
                     * BltMaskBitMapRastPort expects */
                    LONG mb40 = odd ? odd->BytesPerRow : 6;
                    PLANEPTR m40 = AllocRaster(mb40 * 8, 20);
                    struct Window *over;
                    bad = 0;
                    if (odd && m40) {
                        /* short runs everywhere: a diagonal pattern */
                        for (y = 0; y < 20; y++)
                            for (x = 0; x < 40; x++) {
                                UBYTE bit = 0x80 >> (x & 7);
                                if ((x + 2 * y) % 7 < 4) m40[y * mb40 + (x >> 3)] |= bit;
                                else                     m40[y * mb40 + (x >> 3)] &= ~bit;
                            }
                        InitRastPort(&srp);
                        srp.BitMap = odd;
                        for (y = 0; y < 20; y++)
                            for (x = 0; x < 40; x++) {
                                SetAPen(&srp, pen_other(x, y));
                                WritePixel(&srp, x, y);
                            }
                        bad += masked_case(rp, rw, rh, "40-wide planar", odd, pen_other, 1, 2, 424, 342,
                                           37, 17, m40, mb40, 0xff, deep, 421, 340, 48, 22, &n);
                        k2++;
                    }
                    if (fast) {
                        InitRastPort(&srp);
                        srp.BitMap = fast;
                        for (y = 0; y < 32; y++)
                            for (x = 0; x < 64; x++) {
                                SetAPen(&srp, pen_friend(x, y));
                                WritePixel(&srp, x, y);
                            }
                        bad += masked_case(rp, rw, rh, "fast-RAM source", fast, pen_friend, 3, 0, 425, 340,
                                           58, 32, maskPl, 8, 0xff, deep, 421, 340, 72, 32, &n);
                        k2++;
                    }
                    /* a write mask: only the low four bits may change */
                    bad += masked_case(rp, rw, rh, "write mask", friendBM, pen_friend, 0, 0, 423, 340,
                                       64, 32, maskPl, 8, 0x0f, deep, 421, 340, 72, 32, &n);
                    /* the window's right, bottom and left edges cut the blit */
                    bad += masked_case(rp, rw, rh, "right edge", friendBM, pen_friend, 0, 0, rw - 30, 300,
                                       64, 32, maskPl, 8, 0xff, deep, rw - 34, 300, 34, 32, &n);
                    bad += masked_case(rp, rw, rh, "bottom edge", planarBM, pen_planar, 0, 0, 200, rh - 12,
                                       64, 32, maskPl, 8, 0xff, deep, 200, rh - 16, 64, 16, &n);
                    bad += masked_case(rp, rw, rh, "left edge", friendBM, pen_friend, 0, 0, -20, 300,
                                       64, 32, maskPl, 8, 0xff, deep, 0, 300, 44, 32, &n);
                    k2 += 4;
                    /* an obscured window: another window over part of the area;
                     * the covered part goes to the backing store, and must be
                     * right there and on screen once uncovered */
                    over = OpenWindowTags(NULL, WA_CustomScreen, (ULONG)s, WA_Left, 440, WA_Top, 12 + 345,
                                          WA_Width, 30, WA_Height, 20, WA_Flags, WFLG_BORDERLESS |
                                          WFLG_SMART_REFRESH, TAG_DONE);
                    if (over) {
                        LONG n0 = n;
                        bad += masked_case(rp, rw, rh, "obscured", friendBM, pen_friend, 0, 0, 423, 340,
                                           64, 32, maskPl, 8, 0xff, deep, 421, 340, 72, 32, &n);
                        CloseWindow(over);
                        WaitBlit();
                        /* uncovered: the same pixels, now from the screen */
                        for (y = 340; y < 372; y++)
                            for (x = 421; x < 493; x++) {
                                LONG want = (x * 3 + y * 5) & 255, mx = x - 423, my = y - 340;
                                if (x >= 423 && x < 487 && (maskPl[my * 8 + (mx >> 3)] & (0x80 >> (mx & 7))))
                                    want = pen_friend(mx, my);
                                n++;
                                if (ReadPixel(rp, x, y) != want && bad++ < 3)
                                    printf("  masked uncovered WRONG at %ld,%ld\n", (long)x, (long)y);
                            }
                        (void)n0;
                        k2++;
                    }
                    printf("  masked cases check (%ld cases): %ld wrong of %ld\n", (long)k2, (long)bad, (long)n);

                    /* the other way: the screen into a planar bitmap (Workbench
                     * does it while it opens a drawer), at odd offsets and
                     * widths, all planes and then only planes 0-3 */
                    {
                        struct BitMap *pb = AllocBitMap(96, 24, 8, BMF_CLEAR, NULL);
                        LONG pbad = 0, pn = 0, t;
                        if (pb) {
                            InitRastPort(&srp);
                            srp.BitMap = pb;
                            for (y = 0; y < 24; y++)
                                for (x = 0; x < 90; x++) {
                                    SetAPen(rp, (x * 5 + y * 23 + 1) & 255);
                                    WritePixel(rp, 421 + x, 340 + y);
                                }
                            for (t = 0; t < 6; t++) {
                                /* cases 4 and 5: minterms other than a copy - XOR (0x60)
                                 * and the destination inverted (0x50) */
                                LONG sx0 = t & 3, dx0 = 3 + (t & 3) * 5, ww = 61 + (t & 3) * 7;
                                UBYTE pm = t == 3 ? 0x0f : 0xff, mt = t == 4 ? 0x60 : t == 5 ? 0x50 : 0xc0;
                                SetRast(&srp, 0x5a);
                                ClipBlit(rp, 421 + sx0, 340, &srp, dx0, 1, ww, 22, mt);
                                if (pm != 0xff) {
                                    /* planes 0-3 only: BltBitMap with a plane mask */
                                    SetRast(&srp, 0x5a);
                                    BltBitMap(rp->BitMap, w->LeftEdge + 421 + sx0, w->TopEdge + 340, pb,
                                              dx0, 1, ww, 22, 0xc0, pm, NULL);
                                }
                                WaitBlit();
                                for (y = 0; y < 24; y++)
                                    for (x = 0; x < 96; x++) {
                                        LONG want = 0x5a, got = ReadPixel(&srp, x, y);
                                        if (x >= dx0 && x < dx0 + ww && y >= 1 && y < 23) {
                                            LONG s2 = ((x - dx0 + sx0) * 5 + (y - 1) * 23 + 1) & 255;
                                            LONG o = mt == 0x60 ? (s2 ^ 0x5a) : mt == 0x50 ? (~0x5a & 255) : s2;
                                            want = (0x5a & ~pm) | (o & pm);
                                        }
                                        pn++;
                                        if (got != want && pbad++ < 40)
                                            printf("  to-planar WRONG at %ld,%ld (case %ld): %ld, want %ld\n",
                                                   (long)x, (long)y, (long)t, (long)got, (long)want);
                                    }
                            }
                            /* and back: the planar bitmap's RastPort into the window */
                            for (y = 0; y < 24; y++)
                                for (x = 0; x < 96; x++) {
                                    SetAPen(&srp, (x * 9 + y * 13 + 2) & 255);
                                    WritePixel(&srp, x, y);
                                }
                            for (t = 0; t < 2; t++) {
                                LONG sx0 = 1 + t * 3, dx0 = 423 + t * 5, ww = 70 - t * 9;
                                SetAPen(rp, 0x33);
                                RectFill(rp, 421, 340, 520, 365);
                                ClipBlit(&srp, sx0, 2, rp, dx0, 341, ww, 20, 0xc0);
                                WaitBlit();
                                for (y = 340; y < 366; y++)
                                    for (x = 421; x < 521; x++) {
                                        LONG want = 0x33;
                                        if (x >= dx0 && x < dx0 + ww && y >= 341 && y < 361)
                                            want = ((x - dx0 + sx0) * 9 + (y - 341 + 2) * 13 + 2) & 255;
                                        pn++;
                                        if (ReadPixel(rp, x, y) != want && pbad++ < 40)
                                            printf("  from-planar WRONG at %ld,%ld (case %ld)\n", (long)x, (long)y, (long)t);
                                    }
                            }
                            printf("  to-planar check: %ld wrong of %ld\n", (long)pbad, (long)pn);
                            FreeBitMap(pb);
                        }
                    }
                    if (m40) FreeRaster(m40, mb40 * 8, 20);
                    if (odd) FreeBitMap(odd);
                    if (fast) FreeBitMap(fast);
                }
            }
        }
    }
    if (depth == 8) {
        /* line exactness: graphics.library's own lines in a planar bitmap
         * against the same lines drawn into the screen window */
        /* 100 rows are compared; the last text line reaches row 89 plus the
         * font's height, and Text into a RastPort with no layer is not
         * clipped, so the rows below them leave room for it */
        struct BitMap *lb = AllocBitMap(160, 100 + w->RPort->TxHeight, 8, BMF_CLEAR, NULL);
        if (lb) {
            struct RastPort lrp;
            LONG k, x, y, bad = 0;
            static const WORD ln[][4] = {
                { 0, 0, 159, 99 }, { 0, 99, 159, 0 }, { 5, 50, 150, 52 }, { 80, 2, 82, 97 },
                { 10, 10, 10, 90 }, { 2, 30, 157, 30 }, { 150, 95, 3, 7 }, { 40, 90, 120, 3 },
                { 0, 0, 159, 20 }, { 159, 0, 0, 60 }, { 30, 0, 31, 99 }, { 70, 70, 71, 71 },
                /* exact ties (2 x short = long), each direction */
                { 0, 0, 100, 50 }, { 120, 90, 20, 40 }, { 0, 99, 40, 19 }, { 150, 0, 110, 80 },
                /* short ties (drawn by the CPU even with a line blitter) */
                { 100, 60, 140, 80 }, { 140, 95, 100, 75 }, { 60, 99, 50, 79 }, { 20, 60, 30, 80 },
            };
            InitRastPort(&lrp);
            lrp.BitMap = lb;
            SetRast(w->RPort, 0);
            for (k = 0; k < (LONG)(sizeof(ln) / sizeof(ln[0])); k++) {
                SetAPen(&lrp, 1 + k); Move(&lrp, ln[k][0], ln[k][1]); Draw(&lrp, ln[k][2], ln[k][3]);
                SetAPen(w->RPort, 1 + k);
                Move(w->RPort, 300 + ln[k][0], 200 + ln[k][1]);
                Draw(w->RPort, 300 + ln[k][2], 200 + ln[k][3]);
            }
            /* patterned ties: the general per-pixel path */
            SetDrPt(&lrp, 0xf0f0); SetDrPt(w->RPort, 0xf0f0);
            SetAPen(&lrp, 30); SetAPen(w->RPort, 30);
            Move(&lrp, 60, 5); Draw(&lrp, 140, 45);
            Move(w->RPort, 360, 205); Draw(w->RPort, 440, 245);
            Move(&lrp, 155, 90); Draw(&lrp, 125, 30);
            Move(w->RPort, 455, 290); Draw(w->RPort, 425, 230);
            SetDrPt(&lrp, 0xffff); SetDrPt(w->RPort, 0xffff);
            WaitBlit();
            for (y = 0; y < 100; y++)
                for (x = 0; x < 160; x++) {
                    LONG a = ReadPixel(&lrp, x, y), b = ReadPixel(w->RPort, 300 + x, 200 + y);
                    if (a != b && bad++ < 3)
                        printf("  line WRONG at %ld,%ld: native %ld, screen %ld\n",
                               (long)x, (long)y, (long)a, (long)b);
                }
            printf("  line check: %ld wrong of 16000\n", (long)bad);

            /* text exactness: JAM1 over a coloured background, JAM2, and
             * JAM2 + INVERSVID, native (planar) against the screen. In the
             * ROM's topaz 8, whatever the screen's font: the planar RastPort
             * has no layer, so nothing clips its text, and a font taller
             * than 11 pixels ran past the bitmap's last row into the next
             * plane and the memory after the last one (issue #48). */
            {
                static const UBYTE modes[3] = { JAM1, JAM2, JAM2 | INVERSVID };
                static struct TextAttr topaz8 = { (STRPTR)"topaz.font", 8, 0, FPF_ROMFONT };
                struct TextFont *wfont = w->RPort->Font, *tf = OpenFont(&topaz8);
                bad = 0;
                if (!tf)
                    printf("  text check: no topaz 8, skipped\n");
                else {
                SetFont(w->RPort, tf);
                SetAPen(&lrp, 3); RectFill(&lrp, 0, 0, 159, 99);
                SetAPen(w->RPort, 3); RectFill(w->RPort, 300, 200, 459, 299);
                SetFont(&lrp, w->RPort->Font);
                for (k = 0; k < 3; k++) {
                    SetDrMd(&lrp, modes[k]); SetAPen(&lrp, 5 + k); SetBPen(&lrp, 9 + k);
                    Move(&lrp, 3 + k, 12 + k * 20 + w->RPort->TxBaseline);
                    Text(&lrp, line, 19);
                    SetDrMd(w->RPort, modes[k]); SetAPen(w->RPort, 5 + k); SetBPen(w->RPort, 9 + k);
                    Move(w->RPort, 303 + k, 212 + k * 20 + w->RPort->TxBaseline);
                    Text(w->RPort, line, 19);
                }
                /* JAM1 at four x alignments and in four pens, white among
                 * them (IBrowse's page text on the A2000 came out striped
                 * at 16 bits: transparent expansion and the destination's
                 * alignment or the colour's bytes) */
                for (k = 0; k < 4; k++) {
                    static const UBYTE tp[4] = { 2, 200, 255, 31 };   /* 200, 255: bytes from $80 up */
                    SetDrMd(&lrp, JAM1); SetAPen(&lrp, tp[k]);
                    Move(&lrp, 4 + k * 13, 62 + k * 9 + w->RPort->TxBaseline);
                    Text(&lrp, line, 8);
                    SetDrMd(w->RPort, JAM1); SetAPen(w->RPort, tp[k]);
                    Move(w->RPort, 304 + k * 13, 262 + k * 9 + w->RPort->TxBaseline);
                    Text(w->RPort, line, 8);
                }
                WaitBlit();
                for (y = 0; y < 100; y++)
                    for (x = 0; x < 160; x++) {
                        LONG a = ReadPixel(&lrp, x, y), b = ReadPixel(w->RPort, 300 + x, 200 + y);
                        if (a != b && bad++ < 3)
                            printf("  text WRONG at %ld,%ld: native %ld, screen %ld\n",
                                   (long)x, (long)y, (long)a, (long)b);
                    }
                printf("  text check: %ld wrong of 16000\n", (long)bad);
                if (bad) {
                    /* what is there: the first text row's area, native then screen */
                    for (k = 0; k < 2; k++)
                        for (y = 11; y < 21; y++) {
                            for (x = 0; x < 40; x++) {
                                LONG v = k ? ReadPixel(w->RPort, 300 + x, 200 + y) : ReadPixel(&lrp, x, y);
                                printf("%02lx", (long)v & 0xff);
                            }
                            printf(k ? " S\n" : " N\n");
                        }
                }
                SetFont(w->RPort, wfont);
                CloseFont(tf);
                }
            }

            /* fill exactness, straight after text (the blitter's registers
             * are as a text expansion left them): a blitter-sized and a
             * tiny rectangle, each checked with a 2-pixel ring around it */
            {
                static const WORD fr[2][4] = { { 311, 213, 347, 235 }, { 400, 250, 402, 252 } };
                LONG total = 0;
                bad = 0;
                SetDrMd(w->RPort, JAM1);
                SetAPen(w->RPort, 3); RectFill(w->RPort, 300, 200, 459, 299);
                SetDrMd(w->RPort, JAM2); SetAPen(w->RPort, 6); SetBPen(w->RPort, 9);
                Move(w->RPort, 303, 285 + w->RPort->TxBaseline);
                Text(w->RPort, line, 10);
                for (k = 0; k < 2; k++) {
                    SetAPen(w->RPort, 77 + k);
                    RectFill(w->RPort, fr[k][0], fr[k][1], fr[k][2], fr[k][3]);
                }
                WaitBlit();
                for (k = 0; k < 2; k++)
                    for (y = fr[k][1] - 2; y <= fr[k][3] + 2; y++)
                        for (x = fr[k][0] - 2; x <= fr[k][2] + 2; x++, total++) {
                            LONG in = x >= fr[k][0] && x <= fr[k][2] && y >= fr[k][1] && y <= fr[k][3];
                            LONG got = ReadPixel(w->RPort, x, y);
                            if (got != (in ? 77 + k : 3) && bad++ < 3)
                                printf("  fill WRONG at %ld,%ld: %ld\n", (long)x, (long)y, (long)got);
                        }
                printf("  fill check: %ld wrong of %ld\n", (long)bad, (long)total);
            }

            /* patterned fills: every pixel against the pattern, anchored at
             * the RastPort's origin, JAM1 and JAM2, with and without
             * INVERSVID, 2 and 8 rows, at x mod 16 = 0, 5 and 11 */
            {
                static const UBYTE dms[4] = { JAM1, JAM2, JAM1 | INVERSVID, JAM2 | INVERSVID };
                LONG total = 0, m, sz, xo;
                bad = 0;
                for (sz = 1; sz <= 3; sz += 2)
                    for (m = 0; m < 4; m++)
                        for (xo = 0; xo < 3; xo++) {
                            LONG x0 = 304 + (LONG)(xo * 5 + xo * xo) % 16 + xo * 48, y0 = 203 + m * 23 + sz;
                            LONG x1 = x0 + 41, y1 = y0 + 19;
                            SetDrMd(w->RPort, JAM1); SetAPen(w->RPort, 3);
                            RectFill(w->RPort, x0 - 2, y0 - 2, x1 + 2, y1 + 2);
                            SetDrMd(w->RPort, dms[m]); SetAPen(w->RPort, 77); SetBPen(w->RPort, 9);
                            SetAfPt(w->RPort, fillPat, sz);
                            RectFill(w->RPort, x0, y0, x1, y1);
                            SetAfPt(w->RPort, NULL, 0);
                            WaitBlit();
                            for (y = y0 - 2; y <= y1 + 2; y++)
                                for (x = x0 - 2; x <= x1 + 2; x++, total++) {
                                    LONG in = x >= x0 && x <= x1 && y >= y0 && y <= y1, want = 3, got;
                                    if (in) {
                                        LONG bit = (fillPat[y & ((1 << sz) - 1)] >> (15 - (x & 15))) & 1;
                                        if (dms[m] & INVERSVID) bit ^= 1;
                                        want = bit ? 77 : (dms[m] & JAM2) ? 9 : 3;
                                    }
                                    got = ReadPixel(w->RPort, x, y);
                                    if (got != want && bad++ < 3)
                                        printf("  pattern fill WRONG at %ld,%ld (size %ld, mode %ld): %ld, not %ld\n",
                                               (long)x, (long)y, (long)sz, (long)m, (long)got, (long)want);
                                }
                        }
                printf("  pattern fill check: %ld wrong of %ld\n", (long)bad, (long)total);
            }

            /* BitMapScale: a friend bitmap of random pens scaled into the
             * screen up and down, every pixel against the nearest source
             * pixel, and the one-pixel frame around it untouched */
            {
                static const WORD f[][4] = { { 1, 4, 1, 4 }, { 2, 5, 3, 7 }, { 1, 3, 1, 2 }, { 3, 2, 2, 1 }, { 5, 3, 1, 1 } };
                struct BitMap *sb = AllocBitMap(64, 32, 8, BMF_CLEAR, w->RPort->BitMap);
                LONG total = 0, k2;
                bad = 0;
                if (sb) {
                    struct RastPort brp;
                    ULONG sd = 4711;
                    InitRastPort(&brp);
                    brp.BitMap = sb;
                    for (y = 0; y < 32; y++)
                        for (x = 0; x < 64; x++) {
                            sd = sd * 1103515245UL + 12345UL;
                            SetAPen(&brp, 16 + (sd >> 16) % 200);
                            WritePixel(&brp, x, y);
                        }
                    for (k2 = 0; k2 < 5; k2++) {
                        struct BitScaleArgs a;
                        LONG ox = w->LeftEdge + w->BorderLeft, oy = w->TopEdge + w->BorderTop;
                        LONG dx = 300 + k2, dy = 200, sw = 40 - k2 * 3, sh = 24 - k2 * 2;
                        SetDrMd(w->RPort, JAM1); SetAPen(w->RPort, 3);
                        RectFill(w->RPort, dx - 2, dy - 2, dx + 200, dy + 175);
                        WaitBlit();
                        memset(&a, 0, sizeof a);
                        a.bsa_SrcX = 3 + k2; a.bsa_SrcY = 2 + k2;
                        a.bsa_SrcWidth = sw; a.bsa_SrcHeight = sh;
                        a.bsa_XSrcFactor = f[k2][0]; a.bsa_XDestFactor = f[k2][1];
                        a.bsa_YSrcFactor = f[k2][2]; a.bsa_YDestFactor = f[k2][3];
                        a.bsa_DestX = ox + dx; a.bsa_DestY = oy + dy;
                        a.bsa_SrcBitMap = sb; a.bsa_DestBitMap = w->RPort->BitMap;
                        BitMapScale(&a);
                        WaitBlit();
                        for (y = -1; y <= (LONG)a.bsa_DestHeight; y++)
                            for (x = -1; x <= (LONG)a.bsa_DestWidth; x++, total++) {
                                LONG want = 3, got;
                                if (x >= 0 && y >= 0 && x < (LONG)a.bsa_DestWidth && y < (LONG)a.bsa_DestHeight) {
                                    LONG sx = scale_ref(x, f[k2][0], f[k2][1]), sy = scale_ref(y, f[k2][2], f[k2][3]);
                                    if (sx >= sw) sx = sw - 1;
                                    if (sy >= sh) sy = sh - 1;
                                    want = ReadPixel(&brp, 3 + k2 + sx, 2 + k2 + sy);
                                }
                                got = ReadPixel(w->RPort, dx + x, dy + y);
                                if (got != want && bad++ < 3)
                                    printf("  scale WRONG at %ld,%ld (case %ld): %ld, not %ld\n",
                                           (long)x, (long)y, (long)k2, (long)got, (long)want);
                            }
                    }
                    FreeBitMap(sb);
                }
                printf("  scale check: %ld wrong of %ld\n", (long)bad, (long)total);
            }
            FreeBitMap(lb);
        }
    }
    {
        /* planar bitmaps in fast RAM, which the blitter cannot reach and
         * Prism copies itself, against the same blits on chip RAM copies done
         * by the blitter: the planes must come out byte for byte the same */
        static const WORD ops[][9] = {   /* sx sy dx dy w h minterm mask same */
            { 0, 0, 0, 0, 160, 40, 0xc0, 0xff, 0 }, { 3, 2, 11, 5, 97, 30, 0xc0, 0xff, 0 },
            { 13, 1, 2, 3, 61, 20, 0x60, 0xff, 0 }, { 7, 4, 9, 4, 120, 25, 0x30, 0xff, 0 },
            { 5, 5, 6, 1, 33, 17, 0x80, 0x0f, 0 }, { 1, 1, 30, 2, 100, 30, 0xe0, 0xf0, 0 },
            { 2, 3, 4, 5, 40, 10, 0x00, 0xff, 0 }, { 9, 9, 3, 3, 21, 7, 0xf0, 0xff, 0 },
            { 10, 5, 17, 8, 80, 20, 0xc0, 0xff, 1 }, { 17, 8, 9, 3, 90, 25, 0xc0, 0xff, 1 },
            { 0, 0, 1, 0, 150, 40, 0xc0, 0xff, 1 } };
        struct BitMap bs[2], bd[2];
        PLANEPTR mem[2][2][8];
        LONG side, pl, i2, xb, diff = 0, total = 0, okm = 1;
        ULONG seed = 12345;
        for (side = 0; side < 2; side++)
            for (i2 = 0; i2 < 2; i2++) {
                struct BitMap *b = i2 ? &bd[side] : &bs[side];
                InitBitMap(b, 8, 160, 40);
                for (pl = 0; pl < 8; pl++) {
                    mem[side][i2][pl] = AllocVec(RASSIZE(160, 40), (side ? MEMF_FAST : MEMF_CHIP) | MEMF_CLEAR);
                    if (!mem[side][i2][pl]) okm = 0;
                    b->Planes[pl] = mem[side][i2][pl];
                }
            }
        if (okm) {
            for (i2 = 0; i2 < 2; i2++)
                for (pl = 0; pl < 8; pl++)
                    for (xb = 0; xb < RASSIZE(160, 40); xb++) {
                        seed = seed * 1103515245UL + 12345;
                        mem[0][i2][pl][xb] = mem[1][i2][pl][xb] = (UBYTE)(seed >> 16);
                    }
            for (i2 = 0; i2 < (LONG)(sizeof(ops) / sizeof(ops[0])); i2++)
                for (side = 0; side < 2; side++) {
                    const WORD *o = ops[i2];
                    struct BitMap *src = o[8] ? &bd[side] : &bs[side];
                    BltBitMap(src, o[0], o[1], &bd[side], o[2], o[3], o[4], o[5], (UBYTE)o[6], (UBYTE)o[7], NULL);
                    WaitBlit();
                }
            for (pl = 0; pl < 8; pl++)
                for (xb = 0; xb < RASSIZE(160, 40); xb++, total++)
                    if (mem[0][1][pl][xb] != mem[1][1][pl][xb] && diff++ < 3)
                        printf("  fast-RAM planar WRONG: plane %ld byte %ld: %02x, blitter %02x\n", (long)pl,
                               (long)xb, mem[1][1][pl][xb], mem[0][1][pl][xb]);
            printf("  fast-RAM planar check (%ld blits): %ld wrong of %ld bytes\n",
                   (long)(sizeof(ops) / sizeof(ops[0])), (long)diff, (long)total);
        } else
            printf("  fast-RAM planar check: skipped (no fast RAM for the test bitmaps)\n");
        for (side = 0; side < 2; side++)
            for (i2 = 0; i2 < 2; i2++)
                for (pl = 0; pl < 8; pl++)
                    if (mem[side][i2][pl]) FreeVec(mem[side][i2][pl]);
    }
    {
        /* ClipBlit from a planar RastPort in fast RAM into one in chip RAM
         * (neither Prism's: the ROM's ClipBlit would have the blitter read
         * fast RAM), against the same ClipBlit from a chip RAM copy */
        static const WORD ops[][7] = {   /* sx sy dx dy w h minterm */
            { 0, 0, 0, 0, 160, 40, 0xc0 }, { 3, 2, 11, 5, 97, 30, 0xc0 },
            { 13, 1, 2, 3, 61, 20, 0x60 }, { 7, 4, 9, 4, 120, 25, 0x30 },
            { 1, 1, 30, 2, 100, 30, 0xe0 } };
        struct BitMap bsrc[2], bdst[2];
        struct RastPort rs[2], rd[2];
        PLANEPTR mem[2][2][8];
        LONG side, pl, i2, xb, diff = 0, total = 0, okm = 1;
        ULONG seed = 54321;
        for (side = 0; side < 2; side++) {
            InitBitMap(&bsrc[side], 8, 160, 40);
            InitBitMap(&bdst[side], 8, 160, 40);
            for (pl = 0; pl < 8; pl++) {
                /* side 1's source is the fast RAM one; both destinations chip */
                mem[side][0][pl] = AllocVec(RASSIZE(160, 40), (side ? MEMF_FAST : MEMF_CHIP) | MEMF_CLEAR);
                mem[side][1][pl] = AllocVec(RASSIZE(160, 40), MEMF_CHIP | MEMF_CLEAR);
                if (!mem[side][0][pl] || !mem[side][1][pl]) okm = 0;
                bsrc[side].Planes[pl] = mem[side][0][pl];
                bdst[side].Planes[pl] = mem[side][1][pl];
            }
            InitRastPort(&rs[side]); rs[side].BitMap = &bsrc[side];
            InitRastPort(&rd[side]); rd[side].BitMap = &bdst[side];
        }
        if (okm) {
            for (i2 = 0; i2 < 2; i2++)
                for (pl = 0; pl < 8; pl++)
                    for (xb = 0; xb < RASSIZE(160, 40); xb++) {
                        seed = seed * 1103515245UL + 12345;
                        mem[0][i2][pl][xb] = mem[1][i2][pl][xb] = (UBYTE)(seed >> 16);
                    }
            for (i2 = 0; i2 < (LONG)(sizeof(ops) / sizeof(ops[0])); i2++)
                for (side = 0; side < 2; side++) {
                    const WORD *o = ops[i2];
                    ClipBlit(&rs[side], o[0], o[1], &rd[side], o[2], o[3], o[4], o[5], (UBYTE)o[6]);
                    WaitBlit();
                }
            for (pl = 0; pl < 8; pl++)
                for (xb = 0; xb < RASSIZE(160, 40); xb++, total++)
                    if (mem[0][1][pl][xb] != mem[1][1][pl][xb] && diff++ < 3)
                        printf("  fast-RAM ClipBlit WRONG: plane %ld byte %ld: %02x, from chip %02x\n", (long)pl,
                               (long)xb, mem[1][1][pl][xb], mem[0][1][pl][xb]);
            printf("  fast-RAM ClipBlit check (%ld blits): %ld wrong of %ld bytes\n",
                   (long)(sizeof(ops) / sizeof(ops[0])), (long)diff, (long)total);
        } else
            printf("  fast-RAM ClipBlit check: skipped (no fast RAM for the test bitmaps)\n");
        for (side = 0; side < 2; side++)
            for (i2 = 0; i2 < 2; i2++)
                for (pl = 0; pl < 8; pl++)
                    if (mem[side][i2][pl]) FreeVec(mem[side][i2][pl]);
    }
    if (maskPl) FreeRaster(maskPl, 64, 32);
    if (planarBM) FreeBitMap(planarBM);
    if (friendBM) FreeBitMap(friendBM);
    rc = 0;
out:
    if (w) CloseWindow(w);
    if (s) CloseScreen(s);
    if (TimerBase) CloseDevice((struct IORequest *)&tr);
    if (mp) DeleteMsgPort(mp);
    if (IntuitionBase) CloseLibrary((struct Library *)IntuitionBase);
    if (GfxBase) CloseLibrary((struct Library *)GfxBase);
    FreeArgs(rda);
    return rc;
}
