/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * romtest [MODEID=$7A000001] [ONLY=lines|scale|pixels|text] [VERBOSE] :
 * the drawing calls PrismD takes over, against graphics.library's own in a
 * planar bitmap, in the corners the other tests leave out.
 *
 *   lines   Draw and PolyDraw with a line pattern (the ROM carries the
 *           pattern on from one Draw to the next and starts it again at a
 *           Move), in every draw mode, with ONE_DOT, with a write mask; and
 *           what the calls leave in the RastPort.
 *   scale   BitMapScale: the size it reports (the ROM's is ScalerDiv's) and
 *           the pixels, making smaller and larger.
 *   pixels  WritePixel in all eight draw modes with write masks, and the
 *           line, array and chunky calls: pixels, arrays read, results.
 *   text    Text with made-up fonts (proportional with kerning, right to
 *           left, colour), draw modes, styles, spacing, a write mask, and
 *           ClearEOL and ClearScreen.
 *
 * Everything is drawn twice, in a planar bitmap by the ROM and in a window
 * on the screen, and has to be the same. Two things the ROM gets wrong itself
 * are judged by what it should have drawn: BitMapScale results of one or two
 * rows (it loses the top plane) and, on OS 3.2, array writes 319 pixels wide.
 * On a screen of more than 8 bits COMPLEMENT and write masks are left out:
 * there PrismD inverts the colour, not the pen, and a mask is all or nothing. Prints a line for each group of
 * cases with a difference ("lines poly pattern dm2: 16 of 16 wrong"), with
 * VERBOSE every wrong case, and "romtest: N of M checks failed".
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <graphics/gfx.h>
#include <graphics/gfxmacros.h>
#include <graphics/rastport.h>
#include <graphics/scale.h>
#include <graphics/text.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <proto/dos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct IntuitionBase *IntuitionBase;
struct GfxBase *GfxBase;

#define W 320
#define H 100
#define X0 8
#define Y0 8
#define BW (W + 16)
#define BH (H + 16)

static UBYTE pa[W * H], pb[W * H];
static struct RastPort nrp, trp, *wrp;      /* the ROM's planar one, the temporary one, the window's */
static BOOL verbose;
static BOOL deep;                       /* more than 8 bits: COMPLEMENT inverts the colour, not the pen,
                                         * and a write mask is all or nothing - not compared there */
#define NOT_DEEP(dm, mask) (deep && (((dm) & COMPLEMENT) || (mask) != 0xff))
static ULONG seed;
static LONG bad, done, romodd;           /* romodd: cases where the ROM itself was not what it should be */

static ULONG rnd(void)
{
    seed = seed * 1103515245UL + 12345UL;
    return (seed >> 16) & 0x7fff;
}

/* ---- groups of cases ---------------------------------------------------- */

#define NGROUP 240
static struct Group { char name[44]; WORD bad, done; } groups[NGROUP];
static WORD ngroups;

static void tally(const char *name, BOOL wrong)
{
    WORD i;
    for (i = 0; i < ngroups; i++)
        if (!strcmp(groups[i].name, name))
            break;
    if (i == ngroups) {
        if (ngroups == NGROUP)
            i = NGROUP - 1;
        else {
            strncpy(groups[i].name, name, sizeof(groups[i].name) - 1);
            ngroups++;
        }
    }
    groups[i].done++;
    done++;
    if (wrong) {
        groups[i].bad++;
        bad++;
    }
}

static void report(const char *section)
{
    WORD i, b = 0, d = 0;
    for (i = 0; i < ngroups; i++) {
        if (groups[i].bad)
            printf("  %s: %d of %d wrong\n", groups[i].name, groups[i].bad, groups[i].done);
        b += groups[i].bad;
        d += groups[i].done;
    }
    printf("%s: %d of %d checks failed\n", section, b, d);
    ngroups = 0;
    memset(groups, 0, sizeof(groups));
}

/* ---- the two pictures ---------------------------------------------------- */

static void ground(struct RastPort *rp)
{
    SetDrMd(rp, JAM1);
    rp->Mask = 0xff;
    SetDrPt(rp, 0xffff);
    rp->Flags &= ~ONE_DOT;
    SetAPen(rp, 5);
    RectFill(rp, 0, 0, X0 + W / 2 - 1, BH - 1);
    SetAPen(rp, 0x9a);
    RectFill(rp, X0 + W / 2, 0, BW - 1, BH - 1);
}

/* the differing pixels of the two pictures, the first one in *fx, *fy */
static LONG differ(LONG *fx, LONG *fy)
{
    LONG x, y, wrong = 0;
    WaitBlit();
    ReadPixelArray8(&nrp, X0, Y0, X0 + W - 1, Y0 + H - 1, pa, &trp);
    ReadPixelArray8(wrp, X0, Y0, X0 + W - 1, Y0 + H - 1, pb, &trp);
    for (y = 0; y < H; y++)
        if (memcmp(pa + y * W, pb + y * W, W))
            for (x = 0; x < W; x++)
                if (pa[y * W + x] != pb[y * W + x] && !wrong++) {
                    *fx = x; *fy = y;
                }
    return wrong;
}

/* ---- lines ---------------------------------------------------------------- */

static const char *const kinds[] = { "single", "poly", "polydraw", "triangle", "short", "box" };

static void point(WORD *p)
{
    p[0] = X0 + 4 + rnd() % (W - 8);
    p[1] = Y0 + 4 + rnd() % (H - 8);
}

static void lines(struct RastPort *rp, WORD kind, ULONG s, UWORD ptrn, UBYTE dm, BOOL onedot, UBYTE mask)
{
    WORD p[24], i;

    seed = s;
    ground(rp);
    SetAPen(rp, 2);
    SetBPen(rp, 3);
    SetDrMd(rp, dm);
    rp->Mask = mask;
    SetDrPt(rp, ptrn);
    if (onedot)
        rp->Flags |= ONE_DOT;
    for (i = 0; i < 12; i++)
        point(p + 2 * i);
    switch (kind) {
    case 0:                                  /* each line after a Move of its own */
        for (i = 0; i < 4; i++) {
            Move(rp, p[4 * i], p[4 * i + 1]);
            Draw(rp, p[4 * i + 2], p[4 * i + 3]);
        }
        break;
    case 1:                                  /* one Move, then line after line */
        Move(rp, p[0], p[1]);
        for (i = 1; i < 6; i++)
            Draw(rp, p[2 * i], p[2 * i + 1]);
        break;
    case 2:
        Move(rp, p[0], p[1]);
        PolyDraw(rp, 5, p + 2);
        break;
    case 3:                                  /* closed: the first corner is also the last */
        Move(rp, p[0], p[1]);
        Draw(rp, p[2], p[3]);
        Draw(rp, p[4], p[5]);
        Draw(rp, p[0], p[1]);
        break;
    case 4: {                                /* lines shorter than the pattern */
        WORD x = X0 + W / 2, y = Y0 + H / 2;
        Move(rp, x, y);
        for (i = 0; i < 10; i++) {
            x += (WORD)(rnd() % 19) - 9;
            y += (WORD)(rnd() % 19) - 9;
            Draw(rp, x, y);
        }
        break;
    }
    default: {                               /* level and upright */
        WORD x0 = p[0] < p[2] ? p[0] : p[2], x1 = p[0] < p[2] ? p[2] : p[0];
        WORD y0 = p[1] < p[3] ? p[1] : p[3], y1 = p[1] < p[3] ? p[3] : p[1];
        Move(rp, x0, y0);
        Draw(rp, x1, y0);
        Draw(rp, x1, y1);
        Draw(rp, x0, y1);
        Draw(rp, x0, y0);
    }
    }
}

static void line_case(WORD kind, ULONG s, UWORD ptrn, UBYTE dm, BOOL onedot, UBYTE mask)
{
    char name[44], state[44];
    LONG fx = 0, fy = 0, wrong;
    BOOL st;

    if (NOT_DEEP(dm, mask))
        return;
    lines(&nrp, kind, s, ptrn, dm, onedot, mask);
    lines(wrp, kind, s, ptrn, dm, onedot, mask);
    wrong = differ(&fx, &fy);
    st = nrp.cp_x != wrp->cp_x || nrp.cp_y != wrp->cp_y || ((nrp.linpatcnt ^ wrp->linpatcnt) & 15) ||
         ((nrp.Flags ^ wrp->Flags) & FRST_DOT);
    sprintf(name, "lines %s %s dm%d%s%s", kinds[kind], ptrn == 0xffff ? "solid" : "pattern", dm,
            onedot ? " ONE_DOT" : "", mask != 0xff ? " mask" : "");
    tally(name, wrong != 0);
    sprintf(state, "lines %s: RastPort afterwards", kinds[kind]);
    tally(state, st);
    if (verbose && wrong)
        printf("%s seed %lu pattern %04x WRONG: %ld pixels, first at %ld,%ld\n", name, (unsigned long)s, ptrn,
               (long)wrong, (long)fx, (long)fy);
    if (verbose && st)
        printf("%s seed %lu pattern %04x: pen %d,%d count %d first %d, native %d,%d count %d first %d\n", name,
               (unsigned long)s, ptrn, wrp->cp_x, wrp->cp_y, wrp->linpatcnt & 15, wrp->Flags & FRST_DOT,
               nrp.cp_x, nrp.cp_y, nrp.linpatcnt & 15, nrp.Flags & FRST_DOT);
}

static void test_lines(void)
{
    static const UWORD ptrns[] = { 0xffff, 0xf0f0, 0xaaaa, 0xe4b1 };
    static const UBYTE dms[] = { JAM1, JAM2, COMPLEMENT, COMPLEMENT | JAM2, JAM1 | INVERSVID, JAM2 | INVERSVID };
    WORD k, p, d;
    ULONG s;

    for (k = 0; k < 6; k++)
        for (p = 0; p < 4; p++)
            for (d = 0; d < 6; d++)
                for (s = 1; s <= 2; s++)
                    line_case(k, s * 7 + k, ptrns[p], dms[d], FALSE, 0xff);
    for (k = 0; k < 6; k++)
        for (p = 0; p < 2; p++)
            for (d = 0; d < 3; d++) {
                line_case(k, 31 + k, ptrns[p], dms[d], TRUE, 0xff);
                line_case(k, 41 + k, ptrns[p], dms[d], FALSE, 0x0a);
            }
    ground(&nrp);
    ground(wrp);
    report("lines");
}

/* ---- BitMapScale ---------------------------------------------------------- */

#define SW 64
#define SH 48
#define DW 256
#define DH 96

static UBYTE da[DW * DH], db[DW * DH], src[SW * SH];

/* the ROM's choice of source pixel for pixel i of the result (3.1, measured) */
static ULONG pick(ULONG i, ULONG sf, ULONG df)
{
    return (i * sf + (sf < df ? (sf - 1) / 2 : df / 2)) / df;
}

static void test_scale(struct Screen *scr)
{
    static const UWORD ratio[][2] = { { 1, 1 }, { 1, 2 }, { 2, 1 }, { 1, 3 }, { 3, 1 }, { 2, 5 }, { 5, 2 }, { 3, 4 },
                                      { 4, 3 }, { 3, 7 }, { 7, 3 }, { 1, 5 }, { 5, 1 }, { 10, 3 }, { 3, 10 }, { 2, 3 } };
    static const UWORD size[][2] = { { 1, 1 }, { 4, 3 }, { 5, 7 }, { 16, 8 }, { 33, 20 }, { 40, 31 } };
    struct BitMap *sA = AllocBitMap(SW, SH, 8, BMF_CLEAR, NULL), *dA = AllocBitMap(DW, DH, 8, BMF_CLEAR, NULL);
    struct BitMap *sB = AllocBitMap(SW, SH, 8, BMF_CLEAR, scr->RastPort.BitMap);
    struct BitMap *dB = AllocBitMap(DW, DH, 8, BMF_CLEAR, scr->RastPort.BitMap);
    struct RastPort rsA, rdA, rsB, rdB;
    LONG i, r, z, off;

    if (!sA || !dA || !sB || !dB) {
        printf("scale: no memory for the bitmaps\n");
        goto out;
    }
    InitRastPort(&rsA); rsA.BitMap = sA;
    InitRastPort(&rdA); rdA.BitMap = dA;
    InitRastPort(&rsB); rsB.BitMap = sB;
    InitRastPort(&rdB); rdB.BitMap = dB;
    seed = 99;
    for (i = 0; i < SW * SH; i++)
        da[i] = rnd() >> 3;
    memcpy(db, da, SW * SH);
    WritePixelArray8(&rsA, 0, 0, SW - 1, SH - 1, da, &trp);     /* the ROM's destroys the array: each its own */
    WritePixelArray8(&rsB, 0, 0, SW - 1, SH - 1, db, &trp);
    ReadPixelArray8(&rsA, 0, 0, SW - 1, SH - 1, da, &trp);
    ReadPixelArray8(&rsB, 0, 0, SW - 1, SH - 1, db, &trp);
    memcpy(src, da, SW * SH);
    if (memcmp(da, db, SW * SH)) {
        printf("scale: the two source pictures differ, nothing compared\n");
        tally("scale source", TRUE);
        goto out;
    }
    for (z = 0; z < 6; z++)
        for (r = 0; r < 16; r++)
            for (off = 0; off <= 5; off += 5) {
                struct BitScaleArgs a, b;
                UWORD xs = ratio[r][0], xd = ratio[r][1], ys = ratio[(r + 5) & 15][0], yd = ratio[(r + 5) & 15][1];
                UWORD sw = size[z][0], sh = size[z][1];
                ULONG ew = ScalerDiv(sw, xd, xs), eh = ScalerDiv(sh, yd, ys);
                char name[44];
                BOOL szbad, pxbad = FALSE;
                LONG x, y, fx = -1, fy = 0, na = 0, nb = 0;

                if (off + ew > DW - 8 || 2 + eh > DH - 4 || !ew || !eh)
                    continue;
                memset(&a, 0, sizeof(a));
                a.bsa_SrcX = off; a.bsa_SrcY = off;
                a.bsa_SrcWidth = sw; a.bsa_SrcHeight = sh;
                a.bsa_XSrcFactor = xs; a.bsa_YSrcFactor = ys;
                a.bsa_XDestFactor = xd; a.bsa_YDestFactor = yd;
                a.bsa_DestX = off; a.bsa_DestY = 2;
                b = a;
                a.bsa_SrcBitMap = sA; a.bsa_DestBitMap = dA;
                b.bsa_SrcBitMap = sB; b.bsa_DestBitMap = dB;
                SetRast(&rdA, 7);
                SetRast(&rdB, 7);
                BitMapScale(&a);
                BitMapScale(&b);
                WaitBlit();
                szbad = a.bsa_DestWidth != b.bsa_DestWidth || a.bsa_DestHeight != b.bsa_DestHeight;
                sprintf(name, "scale size, x %s y %s", xs > xd ? "smaller" : xs < xd ? "larger" : "same",
                        ys > yd ? "smaller" : ys < yd ? "larger" : "same");
                tally(name, szbad);
                if (!szbad) {
                    ReadPixelArray8(&rdA, 0, 0, DW - 1, DH - 1, da, &trp);
                    ReadPixelArray8(&rdB, 0, 0, DW - 1, DH - 1, db, &trp);
                    pxbad = memcmp(da, db, DW * DH) != 0;
                    /* which of the two is not what the rule says */
                    for (y = 0; y < DH; y++)
                        for (x = 0; x < DW; x++) {
                            UBYTE want = 7;
                            if (x >= off && x < off + (LONG)ew && y >= 2 && y < 2 + (LONG)eh)
                                want = src[(off + pick(y - 2, ys, yd)) * SW + off + pick(x - off, xs, xd)];
                            if (da[y * DW + x] != want) na++;
                            if (db[y * DW + x] != want) nb++;
                            if (da[y * DW + x] != db[y * DW + x] && fx < 0) { fx = x; fy = y; }
                        }
                    /* the ROM loses the top plane in some results of one or two
                     * rows (3.1 and 3.2): there the rule decides */
                    if (na)
                        pxbad = nb != 0;
                    sprintf(name, "scale pixels, x %s y %s", xs > xd ? "smaller" : xs < xd ? "larger" : "same",
                            ys > yd ? "smaller" : ys < yd ? "larger" : "same");
                    tally(name, pxbad);
                    if (na && !pxbad)
                        romodd++;
                }
                if (verbose && (szbad || pxbad))
                    printf("scale %ux%u at %ld, %u:%u and %u:%u WRONG: %ux%u, native %ux%u (ScalerDiv %lux%lu)%s\n", sw, sh,
                           (long)off, xs, xd, ys, yd, b.bsa_DestWidth, b.bsa_DestHeight, a.bsa_DestWidth,
                           a.bsa_DestHeight, (unsigned long)ew, (unsigned long)eh, pxbad ? ", pixels differ" : "");
                if (verbose && pxbad)
                    printf("  first at %ld,%ld: %02x native %02x; off the rule: %ld pixels, native %ld\n", (long)fx, (long)fy,
                           db[fy * DW + fx], da[fy * DW + fx], (long)nb, (long)na);
            }
out:
    WaitBlit();
    if (sA) FreeBitMap(sA);
    if (dA) FreeBitMap(dA);
    if (sB) FreeBitMap(sB);
    if (dB) FreeBitMap(dB);
    report("scale");
}

/* ---- pixels --------------------------------------------------------------- */

static UBYTE arrA[W * 4 + 64], arrB[W * 4 + 64];

static void test_pixels(void)
{
    static const UBYTE masks[] = { 0xff, 0x0f, 0xa5 }, olds[] = { 0, 5, 0xff };
    static const WORD widths[] = { 1, 7, 16, 17, 100, 319 };
    WORD dm, m, o, wi, v, call;
    char name[44];

    ground(&nrp);
    ground(wrp);
    for (dm = 0; dm < 8; dm++)
        for (m = 0; m < 3; m++)
            for (o = 0; o < 3; o++) {
                struct RastPort *rp[2] = { &nrp, wrp };
                LONG res[2], got[2];
                WORD k, x = X0 + 10 + dm * 4 + m, y = Y0 + 10 + o;
                if (NOT_DEEP(dm, masks[m]))
                    continue;
                for (k = 0; k < 2; k++) {
                    SetDrMd(rp[k], JAM1);
                    rp[k]->Mask = 0xff;
                    SetAPen(rp[k], olds[o]);
                    WritePixel(rp[k], x, y);
                    SetAPen(rp[k], 0x36);
                    SetBPen(rp[k], 0xc9);
                    SetDrMd(rp[k], dm);
                    rp[k]->Mask = masks[m];
                    res[k] = WritePixel(rp[k], x, y);
                    rp[k]->Mask = 0xff;
                    SetDrMd(rp[k], JAM1);
                    got[k] = ReadPixel(rp[k], x, y);
                }
                sprintf(name, "WritePixel dm%d%s", dm, masks[m] != 0xff ? " mask" : "");
                tally(name, got[0] != got[1] || res[0] != res[1]);
                if (verbose && (got[0] != got[1] || res[0] != res[1]))
                    printf("%s %02x over %02x WRONG: pixel %02lx result %ld, native %02lx result %ld\n", name, masks[m],
                           olds[o], (unsigned long)got[1], (long)res[1], (unsigned long)got[0], (long)res[0]);
            }

    /* the line, array and chunky calls: 0 plain, 1 a write mask, 2 a draw mode set (does not count) */
    for (call = 0; call < 5; call++)
        for (wi = 0; wi < 6; wi++)
            for (v = 0; v < 3; v++) {
                static const char *const cn[] = { "WritePixelLine8", "WritePixelArray8", "WriteChunkyPixels",
                                                  "ReadPixelLine8", "ReadPixelArray8" };
                struct RastPort *rp[2] = { &nrp, wrp };
                UBYTE *arr[2] = { arrA, arrB };
                LONG res[2] = { 0, 0 }, fx = 0, fy = 0, wrong, i;
                WORD k, w = widths[wi], h = call == 1 || call == 2 || call == 4 ? 3 : 1;
                WORD x = X0 + (wi & 1), y = Y0 + 20, bpr = w + 3, stride = (w + 15) & ~15;
                BOOL arrbad = FALSE;
                LONG off[2] = { 0, 0 };

                if (deep && v == 1)
                    continue;

                for (k = 0; k < 2; k++) {
                    ground(rp[k]);
                    seed = 5 + call + wi;
                    if (call >= 3) {             /* something to read: a picture of lines */
                        SetAPen(rp[k], 0x41);
                        for (i = 0; i < 12; i++) {
                            Move(rp[k], X0 + rnd() % W, Y0 + 20);
                            Draw(rp[k], X0 + rnd() % W, Y0 + 23);
                        }
                        memset(arr[k], 0xee, sizeof(arrA));
                    } else
                        for (i = 0; i < (LONG)sizeof(arrA); i++)
                            arr[k][i] = rnd() >> 2;
                    SetAPen(rp[k], 0x36);
                    SetBPen(rp[k], 0xc9);
                    if (v == 1) rp[k]->Mask = 0x3c;
                    if (v == 2) SetDrMd(rp[k], COMPLEMENT | INVERSVID);
                    switch (call) {
                    case 0: res[k] = WritePixelLine8(rp[k], x, y, w, arr[k], &trp); break;
                    case 1: res[k] = WritePixelArray8(rp[k], x, y, x + w - 1, y + h - 1, arr[k], &trp); break;
                    case 2: WriteChunkyPixels(rp[k], x, y, x + w - 1, y + h - 1, arr[k], bpr); break;
                    case 3: res[k] = ReadPixelLine8(rp[k], x, y, w, arr[k], &trp); break;
                    default: res[k] = ReadPixelArray8(rp[k], x, y, x + w - 1, y + h - 1, arr[k], &trp);
                    }
                    rp[k]->Mask = 0xff;
                    SetDrMd(rp[k], JAM1);
                }
                wrong = differ(&fx, &fy);
                if (call < 3 && wrong) {         /* which one is not the array (under a mask: its bits only) */
                    UBYTE mk = v == 1 ? 0x3c : 0xff;
                    LONG xx, yy;
                    seed = 5 + call + wi;
                    for (i = 0; i < (LONG)sizeof(arrA); i++)
                        arrA[i] = rnd() >> 2;
                    for (yy = 0; yy < h; yy++)
                        for (xx = 0; xx < w && x - X0 + xx < W; xx++) {
                            UBYTE want = arrA[yy * (call == 2 ? bpr : call == 1 ? stride : 0) + xx];
                            LONG at = (y - Y0 + yy) * W + x - X0 + xx;
                            UBYTE old = x + xx < X0 + W / 2 ? 5 : 0x9a;
                            want = (old & ~mk) | (want & mk);
                            if (pa[at] != want) off[0]++;
                            if (pb[at] != want) off[1]++;
                        }
                }
                /* OS 3.2's ROM writes rows of 319 pixels wrongly in the right half
                 * (3.1 does not): where the ROM's own picture is not the array,
                 * the array decides */
                if (call < 3 && v != 1 && off[0]) {
                    wrong = off[1];
                    romodd++;
                }
                if (call >= 3)                   /* what was read: the pixels of each row, not the padding */
                    for (i = 0; i < h; i++)
                        if (memcmp(arrA + i * stride, arrB + i * stride, w))
                            arrbad = TRUE;
                sprintf(name, "%s%s", cn[call], v == 1 ? " mask" : v == 2 ? " draw mode" : "");
                /* the ROM leaves anything in the upper half of the result */
                tally(name, wrong || arrbad || ((res[0] ^ res[1]) & 0xffff));
                if (verbose && (wrong || arrbad || ((res[0] ^ res[1]) & 0xffff)))
                    printf("%s width %d WRONG: %ld pixels (first at %ld,%ld)%s, result %ld native %ld; not the array: %ld, native %ld\n",
                           name, w, (long)wrong, (long)fx, (long)fy, arrbad ? ", array differs" : "", (long)(res[1] & 0xffff),
                           (long)(res[0] & 0xffff), (long)off[1], (long)off[0]);
            }
    report("pixels");
}

/* ---- text ----------------------------------------------------------------- */

#define NCH 12
#define MOD 24                              /* bytes in a row of the letters' picture */
#define FH 8

struct Made {
    struct ColorTextFont ctf;
    UBYTE data[2][FH * MOD];
    UWORD loc[2 * (NCH + 1)];
    WORD space[NCH + 1], kern[NCH + 1];
};

static const char *const fonts[] = { "topaz", "fixed", "proportional", "right to left", "colour", "mapped colour" };

/* kind 1 fixed, 2 proportional with kerning, 3 the same from right to left,
 * 4 two planes of colour, 5 colour with one colour mapped to the pen */
static void make_font(struct Made *m, WORD kind)
{
    struct TextFont *tf = &m->ctf.ctf_TF;
    WORD c, bit = 0, x, y, pl;

    memset(m, 0, sizeof(*m));
    seed = 1000 + kind;
    for (c = 0; c <= NCH; c++) {
        WORD gw = kind == 1 ? 8 : 3 + rnd() % 10;
        m->loc[2 * c] = bit;
        m->loc[2 * c + 1] = gw;
        m->space[c] = kind == 1 ? 8 : gw + (WORD)(rnd() % 4) - 1;
        m->kern[c] = kind == 1 ? 0 : (WORD)(rnd() % 4) - 1;
        if (kind == 3)                       /* right to left: the pen goes back */
            m->space[c] = -m->space[c];
        for (pl = 0; pl < 2; pl++)
            for (y = 0; y < FH; y++)
                for (x = 0; x < gw; x++)
                    if (rnd() & 0x100)
                        m->data[pl][y * MOD + ((bit + x) >> 3)] |= 0x80 >> ((bit + x) & 7);
        bit += gw;
    }
    tf->tf_Message.mn_Node.ln_Type = NT_FONT;
    tf->tf_Message.mn_Node.ln_Name = "romtest.font";
    tf->tf_Message.mn_Length = kind >= 4 ? sizeof(struct ColorTextFont) : sizeof(struct TextFont);
    tf->tf_YSize = FH;
    tf->tf_Style = kind >= 4 ? FSF_COLORFONT : 0;
    tf->tf_Flags = FPF_DESIGNED | (kind >= 2 ? FPF_PROPORTIONAL : 0) | (kind == 3 ? FPF_REVPATH : 0);
    tf->tf_XSize = 8;
    tf->tf_Baseline = 6;
    tf->tf_BoldSmear = 1;
    tf->tf_LoChar = 'a';
    tf->tf_HiChar = 'a' + NCH - 1;
    tf->tf_CharData = m->data[0];
    tf->tf_Modulo = MOD;
    tf->tf_CharLoc = m->loc;
    if (kind >= 2) {
        tf->tf_CharSpace = m->space;
        tf->tf_CharKern = m->kern;
    }
    if (kind >= 4) {
        m->ctf.ctf_Flags = CT_COLORFONT | (kind == 5 ? CTF_MAPCOLOR : 0);
        m->ctf.ctf_Depth = 2;
        m->ctf.ctf_FgColor = 1;
        m->ctf.ctf_Low = 0;
        m->ctf.ctf_High = 3;
        m->ctf.ctf_PlanePick = 3;
        m->ctf.ctf_PlaneOnOff = 0;
        m->ctf.ctf_CharData[0] = m->data[0];
        m->ctf.ctf_CharData[1] = m->data[1];
    }
}

/* what: 0 Text, 1 ClearEOL after it, 2 ClearScreen after it */
static void play(struct RastPort *rp, struct TextFont *tf, WORD kind, UBYTE style, UBYTE dm, WORD sp, UBYTE mask,
                 WORD what)
{
    static const char s[] = "hadzcab lkjigfe";
    ground(rp);
    SetFont(rp, tf);
    SetSoftStyle(rp, style, FSF_BOLD | FSF_ITALIC | FSF_UNDERLINED);
    rp->TxSpacing = sp;
    SetAPen(rp, 2);
    SetBPen(rp, 3);
    SetDrMd(rp, dm);
    rp->Mask = mask;
    Move(rp, kind == 3 ? X0 + W - 40 : X0 + 40, Y0 + 20 + tf->tf_Baseline);
    Text(rp, s, sizeof(s) - 1);
    Text(rp, "ab", 2);                      /* a second call goes on from the pen position */
    if (what == 1) {
        Move(rp, X0 + 90, Y0 + 20 + tf->tf_Baseline);
        ClearEOL(rp);
    } else if (what == 2) {
        Move(rp, X0 + 90, Y0 + 20 + tf->tf_Baseline);
        ClearScreen(rp);
    }
    SetSoftStyle(rp, 0, FSF_BOLD | FSF_ITALIC | FSF_UNDERLINED);
    rp->TxSpacing = 0;
    rp->Mask = 0xff;
    SetDrMd(rp, JAM1);
}

static void text_case(struct TextFont *tf, WORD kind, UBYTE style, UBYTE dm, WORD sp, UBYTE mask, WORD what)
{
    char name[44];
    LONG fx = 0, fy = 0, wrong;
    BOOL pen;

    if (NOT_DEEP(dm, mask))
        return;
    play(&nrp, tf, kind, style, dm, sp, mask, what);
    play(wrp, tf, kind, style, dm, sp, mask, what);
    wrong = differ(&fx, &fy);
    pen = nrp.cp_x != wrp->cp_x || nrp.cp_y != wrp->cp_y;
    sprintf(name, "text %s dm%d%s%s", fonts[kind], dm, mask != 0xff ? " mask" : "",
            what == 1 ? " ClearEOL" : what == 2 ? " ClearScreen" : "");
    tally(name, wrong || pen);
    if (verbose && (wrong || pen))
        printf("%s style %d spacing %d WRONG: %ld pixels (first at %ld,%ld), pen at %d native %d\n", name, style, sp,
               (long)wrong, (long)fx, (long)fy, wrp->cp_x, nrp.cp_x);
}

static void test_text(void)
{
    static const UBYTE dms[] = { JAM1, JAM2, COMPLEMENT, COMPLEMENT | JAM2, JAM1 | INVERSVID, JAM2 | INVERSVID,
                                 COMPLEMENT | INVERSVID };
    static const UBYTE styles[] = { 0, FSF_BOLD, FSF_ITALIC, FSF_UNDERLINED, FSF_BOLD | FSF_ITALIC | FSF_UNDERLINED };
    static const WORD spacing[] = { 0, 3, -1 };
    struct Made *m = AllocMem(sizeof(*m), MEMF_CHIP | MEMF_PUBLIC);    /* the ROM blits out of a colour font's planes */
    WORD kind, d, s, p;

    if (!m) {
        printf("text: no memory\n");
        return;
    }
    for (kind = 0; kind < 6; kind++) {
        struct TextFont *tf = GfxBase->DefaultFont;
        if (kind) {
            make_font(m, kind);
            tf = &m->ctf.ctf_TF;
        }
        for (d = 0; d < 7; d++) {
            for (s = 0; s < 5; s++)
                for (p = 0; p < 3; p++)
                    text_case(tf, kind, styles[s], dms[d], spacing[p], 0xff, 0);
            text_case(tf, kind, 0, dms[d], 0, 0x0a, 0);
            text_case(tf, kind, FSF_BOLD, dms[d], 0, 0x0a, 0);
        }
        text_case(tf, kind, 0, JAM2, 0, 0xff, 1);
        text_case(tf, kind, 0, JAM1, 0, 0xff, 1);
        text_case(tf, kind, 0, JAM2, 0, 0xff, 2);
        SetFont(&nrp, GfxBase->DefaultFont);
        SetFont(wrp, GfxBase->DefaultFont);
        if (kind)
            StripFont(&m->ctf.ctf_TF);
    }
    FreeMem(m, sizeof(*m));
    report("text");
}

int main(void)
{
    LONG args[3] = { 0, 0, 0 };
    struct RDArgs *rd;
    struct Screen *scr;
    struct Window *w = NULL;
    struct BitMap *bm = NULL, *tbm = NULL;
    char only[12] = "";
    const char *a;
    LONG i;

    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 40);
    GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 40);
    if (!IntuitionBase || !GfxBase)
        return 20;
    rd = ReadArgs("MODEID/K,ONLY/K,VERBOSE/S", args, NULL);
    verbose = args[2] != 0;
    if (args[1])
        strncpy(only, (const char *)args[1], sizeof(only) - 1);
    a = args[0] ? (const char *)args[0] : "$7A000001";
    scr = OpenScreenTags(NULL, SA_DisplayID, strtoul(a + (*a == '$'), NULL, 16), SA_Depth, 8,
                         SA_Title, (ULONG)"romtest", SA_ShowTitle, FALSE, TAG_DONE);
    if (!scr) {
        printf("romtest: no screen in %s\n", a);
        if (rd) FreeArgs(rd);
        return 10;
    }
    if (rd) FreeArgs(rd);
    for (i = 0; i < 256; i++)
        SetRGB32(&scr->ViewPort, i, (ULONG)(i & 7) << 29, (ULONG)((i >> 3) & 7) << 29, (ULONG)(i >> 6) << 30);
    w = OpenWindowTags(NULL, WA_Left, 16, WA_Top, 30, WA_Width, BW, WA_Height, BH, WA_Borderless, TRUE,
                       WA_RMBTrap, TRUE, WA_CustomScreen, (ULONG)scr, TAG_DONE);
    bm = AllocBitMap(BW, BH, 8, BMF_CLEAR, NULL);
    tbm = AllocBitMap(W, 1, 8, 0, NULL);
    if (!w || !bm || !tbm)
        printf("romtest: no window or no memory\n");
    else {
        InitRastPort(&nrp);
        nrp.BitMap = bm;
        InitRastPort(&trp);
        trp.BitMap = tbm;
        wrp = w->RPort;
        deep = GetBitMapAttr(scr->RastPort.BitMap, BMA_DEPTH) > 8;
        if (!only[0] || !strcmp(only, "lines")) test_lines();
        if (!only[0] || !strcmp(only, "scale")) test_scale(scr);
        if (!only[0] || !strcmp(only, "pixels")) test_pixels();
        if (!only[0] || !strcmp(only, "text")) test_text();
        if (romodd)
            printf("(%ld cases where the ROM's own result is off, judged by the rule instead)\n", (long)romodd);
        printf("romtest: %ld of %ld checks failed\n", (long)bad, (long)done);
    }
    if (bm) { WaitBlit(); FreeBitMap(bm); }
    if (tbm) FreeBitMap(tbm);
    if (w) CloseWindow(w);
    CloseScreen(scr);
    CloseLibrary((struct Library *)GfxBase);
    CloseLibrary((struct Library *)IntuitionBase);
    return bad ? 5 : 0;
}
