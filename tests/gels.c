/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 flype */
/* Bobs (gels.c): Workbench drags a Bob for each file. However many there are,
 * the screen under them comes back at the next DrawGList, two screens at
 * once too, and without memory a Bob may be missing but leaves nothing.
 * The screen is touched once a pass, by the finished picture: no flicker.
 * The two screens are of different formats, and nothing goes from one to the other. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <exec/types.h>
#include <exec/memory.h>
#include <graphics/gfx.h>
#include <graphics/gels.h>
#include <graphics/rastport.h>
#include <proto/exec.h>
#include <proto/graphics.h>

#define SCREEN_W 200
#define SCREEN_H 120
#define MOST 100

struct GfxBase *GfxBase = NULL;

/* graphics.library: a bitmap here is a byte a pixel, in Planes[0]; pad says which format it stands for */
static LONG live, bitmapsLeft = -1;         /* allocated; how many more may be, -1: any number */
static BOOL noMemory;
static struct BitMap *mock_AllocBitMap(LONG w, LONG h, UWORD format)
{
    struct BitMap *bm;
    if (!bitmapsLeft)
        return NULL;
    if (bitmapsLeft > 0)
        bitmapsLeft--;
    bm = AllocVec(sizeof(*bm) + w * h, MEMF_CLEAR);
    assert(bm);
    bm->BytesPerRow = w;
    bm->Rows = h;
    bm->pad = format;
    bm->Planes[0] = (PLANEPTR)(bm + 1);
    live++;
    return bm;
}
static void mock_FreeBitMap(struct BitMap *bm)
{
    FreeVec(bm);
    live--;
}
static void *slots_AllocVec(ULONG size, ULONG flags)
{
    return noMemory ? NULL : AllocVec(size, flags);
}
#undef AllocBitMap
#undef FreeBitMap
#undef GetBitMapAttr
#undef InitBitMap
#undef InitRastPort
#undef InitSemaphore
#undef ObtainSemaphore
#undef ReleaseSemaphore
#undef ClipBlit
#undef BltBitMapRastPort
#undef BltMaskBitMapRastPort
#define AllocBitMap(w, h, depth, flags, friend) mock_AllocBitMap(w, h, (friend)->pad)
#define FreeBitMap(bm) mock_FreeBitMap(bm)
#define GetBitMapAttr(bm, attr) 8
#define InitBitMap(bm, depth, w, h) ((void)(w))
#define InitRastPort(rp) memset(rp, 0, sizeof(*(rp)))
#define InitSemaphore(s) ((void)(s))
#define ObtainSemaphore(s) ((void)(s))
#define ReleaseSemaphore(s) ((void)(s))
#define ClipBlit(a, b, c, d, e, f, g, h, i) assert(0)
#define BltBitMapRastPort(a, b, c, d, e, f, g, h, i) assert(0)
#define BltMaskBitMapRastPort(a, b, c, d, e, f, g, h, i, j) assert(0)
#define pbm_get prismint_pbm_get
#include "../src/prismint.h"
#undef pbm_get
static struct PBitMap ofFormat[2] = { { .fmt = 0 }, { .fmt = 1 } };
#define pbm_get(bm) (&ofFormat[(bm)->pad])       /* every bitmap here is one of ours */
#undef AllocVec
#define AllocVec(size, flags) slots_AllocVec(size, flags)
#include "../src/gels.c"

static struct BitMap *watched;              /* a screen, and the blits to it */
static UWORD touches;

/* render.c: from nowhere, a Bob's own pixels, all 255 */
static void blit(const struct BitMap *s, LONG sx, LONG sy, struct BitMap *d, LONG dx, LONG dy, LONG w, LONG h)
{
    LONG x, y;
    if (d == watched)
        touches++;
    assert(!s || s->pad == d->pad);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            LONG fx = sx + x, fy = sy + y, tx = dx + x, ty = dy + y;
            if (tx < 0 || ty < 0 || tx >= d->BytesPerRow || ty >= d->Rows)
                continue;
            if (s && (fx < 0 || fy < 0 || fx >= s->BytesPerRow || fy >= s->Rows))
                continue;
            d->Planes[0][ty * d->BytesPerRow + tx] = s ? s->Planes[0][fy * s->BytesPerRow + fx] : 255;
        }
}
LONG h_ClipBlit(struct Regs *r)
{
    blit(((struct RastPort *)r->a[0])->BitMap, r->d[0], r->d[1], ((struct RastPort *)r->a[1])->BitMap,
         r->d[2], r->d[3], r->d[4], r->d[5]);
    return 1;
}
LONG h_BltBitMapRastPort(struct Regs *r)
{
    blit(NULL, 0, 0, ((struct RastPort *)r->a[1])->BitMap, r->d[2], r->d[3], r->d[4], r->d[5]);
    return 1;
}
LONG h_BltMaskBitMapRastPort(struct Regs *r) { return h_BltBitMapRastPort(r); }

static struct Screen2 {
    struct RastPort rp;
    struct GelsInfo info;
    struct VSprite head, tail, vs[MOST];
    struct Bob bob[MOST];
    struct BitMap *bm;
} screens[2];
static UBYTE before[SCREEN_W * SCREEN_H], wanted[SCREEN_W * SCREEN_H];
static WORD image[2];

static void screen_open(struct Screen2 *s)
{
    s->bm = mock_AllocBitMap(SCREEN_W, SCREEN_H, s - screens);
    memcpy(s->bm->Planes[0], before, sizeof(before));
    s->rp.BitMap = s->bm;
    s->rp.GelsInfo = &s->info;
    s->info.gelHead = &s->head;
    s->info.gelTail = &s->tail;
}

static void bobs_add(struct Screen2 *s, WORD n)
{
    struct VSprite *last = &s->head;
    WORD i;
    for (i = 0; i < n; i++) {
        struct VSprite *v = &s->vs[i];
        memset(v, 0, sizeof(*v));
        memset(&s->bob[i], 0, sizeof(s->bob[i]));
        v->Flags = SAVEBACK | OVERLAY;
        v->Width = 1 + i % 3;
        v->Height = 5;
        v->X = i % 7 * 11 - 4;
        v->Y = i * 3 % 110;
        v->ImageData = image;
        v->VSBob = &s->bob[i];
        s->bob[i].BobVSprite = v;
        s->bob[i].ImageShadow = image;
        last->NextVSprite = v;
        v->PrevVSprite = last;
        last = v;
    }
    last->NextVSprite = &s->tail;
    s->tail.PrevVSprite = last;
}

static void draw(struct Screen2 *s)
{
    struct Regs r;
    memset(&r, 0, sizeof(r));
    r.a[1] = (LONG)&s->rp;
    watched = s->bm;
    touches = 0;
    assert(h_DrawGList(&r));
    if (bitmapsLeft < 0)
        assert(touches == 1);
}

static void bobs_move(struct Screen2 *s, WORD n, WORD dx, WORD dy)
{
    while (n--) {
        s->vs[n].X += dx;
        s->vs[n].Y += dy;
    }
}

/* the screen as it was, with the first n Bobs where they are now */
static void check(struct Screen2 *s, WORD n)
{
    struct BitMap bm;
    WORD i;
    memcpy(wanted, before, sizeof(wanted));
    bm = *s->bm;
    bm.Planes[0] = wanted;
    for (i = 0; i < n; i++)
        blit(NULL, 0, 0, &bm, s->vs[i].X, s->vs[i].Y, s->vs[i].Width * 16, s->vs[i].Height);
    assert(!memcmp(s->bm->Planes[0], wanted, sizeof(wanted)));
}

static void bobs_away(struct Screen2 *s, WORD n)
{
    WORD i;
    for (i = 0; i < n; i++)
        s->bob[i].Flags |= BOBSAWAY;
    draw(s);
    check(s, 0);
    for (i = 0; i < n; i++)
        assert(s->bob[i].Flags & BOBNIX);
}

int main(void)
{
    static const WORD counts[] = { 1, 16, 17, 33, MOST };
    UWORD c;
    WORD step, i;

    for (step = 0; step < SCREEN_H; step++)
        for (i = 0; i < SCREEN_W; i++)
            before[step * SCREEN_W + i] = (step * 31 + i * 7) % 251;
    gels_init();
    screen_open(&screens[0]);
    screen_open(&screens[1]);
    for (c = 0; c < sizeof(counts) / sizeof(counts[0]); c++) {
        WORD n = counts[c];
        bobs_add(&screens[0], n);
        bobs_add(&screens[1], 20);
        for (step = 0; step < 4; step++) {
            draw(&screens[0]);
            check(&screens[0], n);
            draw(&screens[1]);
            check(&screens[1], 20);
            bobs_move(&screens[0], n, 9, step - 1);
            bobs_move(&screens[1], 20, -3, 2);
        }
        bobs_away(&screens[1], 20);
        if (c & 1)
            bobs_away(&screens[0], n);
        else
            for (i = n - 1; i >= 0; i--) {          /* one at a time, by RemIBob */
                struct Regs r;
                memset(&r, 0, sizeof(r));
                r.a[0] = (LONG)&screens[0].bob[i];
                r.a[1] = (LONG)&screens[0].rp;
                assert(h_RemIBob(&r));
                bobs_move(&screens[0], i, 1, 0);
            }
        check(&screens[0], 0);
        assert(live <= 2 + SAVES);                  /* a long drag's bitmaps don't stay */
    }
    for (c = 0; c < 40; c += 3) {
        noMemory = c & 1;                           /* no more slots, or no more bitmaps */
        bitmapsLeft = c;
        bobs_add(&screens[0], 40);
        for (step = 0; step < 3; step++) {
            draw(&screens[0]);
            bobs_move(&screens[0], 40, 10, 1);
        }
        bobs_away(&screens[0], 40);
        noMemory = FALSE;
        bitmapsLeft = -1;
    }
    gels_quit();
    assert(live == 2);
    mock_FreeBitMap(screens[0].bm);
    mock_FreeBitMap(screens[1].bm);
    puts("gels: ok");
    return 0;
}
