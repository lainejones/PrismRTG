/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * Bobs on PrismRTG screens (DrawGList).
 *
 * graphics.library draws GELs straight into a bitmap's planes with the
 * blitter. A PrismRTG bitmap's Planes[] point at a hidden placeholder, so
 * Workbench's dragged icons (Bobs, drawn with DrawGList) went there and
 * nothing moved on the screen (issue #1, 2026-10-09). Here a Bob on one
 * of our bitmaps goes through the ordinary drawing calls instead, which
 * PrismRTG handles: its background is saved with ClipBlit, its image is
 * drawn with BltMaskBitMapRastPort (BltBitMapRastPort without OVERLAY),
 * and the background is put back at the next DrawGList, as the ROM does.
 * All of it in a hidden bitmap, copied to the screen at once: done on the
 * screen, a drag flickers, the more so the more Bobs it has.
 * Sprites (VSprites) can't be shown on an RTG screen and are left alone.
 */
#include <exec/memory.h>
#include <graphics/gels.h>
#include <graphics/rastport.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include "prismint.h"

#define HIDDEN_MOST 4                /* times the Bobs' own area: a larger box is not copied */
#define SAVES 16                     /* slots at first, and kept when no Bob is left; a drag of many
                                      * files is a Bob each, and takes more (saves_grow) */

/* A Bob's saved background: where it came from, and a bitmap of the
 * screen's kind holding it (kept between calls, grown when needed) */
struct Saved {
    struct RastPort *rp;             /* NULL: free slot                  */
    WORD x, y, w, h;
    BOOL valid;                      /* holds a background to put back   */
    struct BitMap *bm;
    UWORD bmW, bmH;
    struct RastPort srp;
};
static struct Saved firstSaves[SAVES];
static struct Saved *saved = firstSaves;
static ULONG savesMax = SAVES;       /* slots in saved[]                 */
static ULONG savedN;                 /* slots in use, in drawing order   */
static struct Saved hidden;          /* where a pass is put together     */
static struct SignalSemaphore gelLock;
static BOOL gelReady;

void gels_init(void)
{
    InitSemaphore(&gelLock);
    gelReady = TRUE;
}

/* Twice the slots. FALSE without the memory: the slots stay as they were. */
static BOOL saves_grow(void)
{
    struct Saved *more;
    if (!(more = AllocVec(2 * savesMax * sizeof(*more), MEMF_ANY | MEMF_CLEAR)))
        return FALSE;
    CopyMem(saved, more, savesMax * sizeof(*more));
    if (saved != firstSaves)
        FreeVec(saved);
    saved = more;
    savesMax *= 2;
    return TRUE;
}

/* No Bob left on any screen: back to the first slots, the others' bitmaps freed. */
static void __attribute__((noinline)) saves_shrink(void)
{
    ULONG i;
    if (saved == firstSaves)
        return;
    for (i = SAVES; i < savesMax; i++)
        if (saved[i].bm)
            FreeBitMap(saved[i].bm);
    CopyMem(saved, firstSaves, sizeof(firstSaves));
    FreeVec(saved);
    saved = firstSaves;
    savesMax = SAVES;
}

/* Its bitmap can be as large as the screen: not kept between drags. */
static void __attribute__((noinline)) hidden_free(void)
{
    if (hidden.bm)
        FreeBitMap(hidden.bm);
    hidden.bm = NULL;
}

/* PrismD is quitting: drop the saved backgrounds. */
void gels_quit(void)
{
    ULONG i;
    if (!gelReady)
        return;
    ObtainSemaphore(&gelLock);
    savedN = 0;
    saves_shrink();
    hidden_free();
    for (i = 0; i < SAVES; i++) {
        if (saved[i].bm)
            FreeBitMap(saved[i].bm);
        saved[i].bm = NULL;
        saved[i].rp = NULL;
    }
    ReleaseSemaphore(&gelLock);
}

/* Room for a w x h background in slot s, like rp's bitmap. The slot's own from
 * an earlier drag only if it is of the same format and board: a screen of
 * another depth would have its colours turned into the old one's, and back. */
static BOOL save_room(struct Saved *s, struct RastPort *rp, WORD w, WORD h)
{
    if (s->bm && s->bmW >= w && s->bmH >= h) {
        const struct PBitMap *had = pbm_get(s->bm), *p = pbm_get(rp->BitMap);
        if (had && p && had->fmt == p->fmt && had->card == p->card)
            return TRUE;
    }
    if (s->bm)
        FreeBitMap(s->bm);
    s->bm = AllocBitMap(w, h, GetBitMapAttr(rp->BitMap, BMA_DEPTH), BMF_MINPLANES, rp->BitMap);
    if (!s->bm)
        return FALSE;
    s->bmW = w;
    s->bmH = h;
    InitRastPort(&s->srp);
    s->srp.BitMap = s->bm;
    return TRUE;
}

/* The Bob's image as a planar bitmap: PlanePick says which planes the
 * image's planes go to, PlaneOnOff what the others are (a NULL plane reads
 * as all zeros, -1 as all ones). */
static void bob_bitmap(const struct VSprite *vs, struct BitMap *bm)
{
    UWORD plane = (vs->Width * 2) * vs->Height / 2;   /* words per image plane */
    WORD *img = vs->ImageData;
    UBYTE i;
    InitBitMap(bm, 8, vs->Width * 16, vs->Height);
    for (i = 0; i < 8; i++) {
        if (vs->PlanePick & (1 << i)) {
            bm->Planes[i] = (PLANEPTR)img;
            img += plane;
        } else
            bm->Planes[i] = (vs->PlaneOnOff & (1 << i)) ? (PLANEPTR)-1 : NULL;
    }
}

/* The blits go straight to PrismRTG's own handlers (render.c), not
 * through graphics.library: a second trip through the patch stub would
 * put the deepest blit chain past the stack budget on the caller's stack
 * (tests/stack_audit.sh). Static, like the image bitmap: all under
 * gelLock. Registers as the library takes them. */
LONG h_ClipBlit(struct Regs *r);
LONG h_BltBitMapRastPort(struct Regs *r);
LONG h_BltMaskBitMapRastPort(struct Regs *r);
static struct Regs gr;
static struct BitMap img;

/* ClipBlit(srcRP a0, xSrc d0, ySrc d1, destRP a1, xDest d2, yDest d3, xSize d4, ySize d5, minterm d6) */
static inline void clip_blit(struct RastPort *s, WORD sx, WORD sy, struct RastPort *d, WORD dx, WORD dy,
                      WORD w, WORD h)
{
    gr.a[0] = (LONG)s; gr.d[0] = sx; gr.d[1] = sy;
    gr.a[1] = (LONG)d; gr.d[2] = dx; gr.d[3] = dy;
    gr.d[4] = w; gr.d[5] = h; gr.d[6] = 0xc0;
    if (!h_ClipBlit(&gr))
        ClipBlit(s, sx, sy, d, dx, dy, w, h, 0xc0);
}

/* Bob image into rp: Blt(Mask)BitMapRastPort(srcBM a0, d0, d1, destRP a1, d2..d6[, mask a2]) */
static inline void bob_draw(struct RastPort *rp, WORD x, WORD y, WORD w, WORD h, PLANEPTR mask)
{
    gr.a[0] = (LONG)&img; gr.d[0] = 0; gr.d[1] = 0;
    gr.a[1] = (LONG)rp; gr.d[2] = x; gr.d[3] = y;
    gr.d[4] = w; gr.d[5] = h;
    if (mask) {
        gr.d[6] = 0xe0;
        gr.a[2] = (LONG)mask;
        if (!h_BltMaskBitMapRastPort(&gr))
            BltMaskBitMapRastPort(&img, 0, 0, rp, x, y, w, h, 0xe0, mask);
    } else {
        gr.d[6] = 0xc0;
        if (!h_BltBitMapRastPort(&gr))
            BltBitMapRastPort(&img, 0, 0, rp, x, y, w, h, 0xc0);
    }
}

/* The pass: its RastPort and list, and where it draws, the hidden bitmap or
 * rp itself. Static, as gr: the deepest blit chain is right at the stack
 * budget, and arguments count too. */
static struct RastPort *passRp;
static struct GelsInfo *passGi;
static struct RastPort *to;
static WORD toX, toY;                /* rp's coordinates of its corner   */
static WORD boxW, boxH;              /* what it holds of rp, 0: it is rp */
static LONG boxX0, boxY0, boxX1, boxY1;
static ULONG boxArea;                /* of the rectangles in the box     */

static void box_add(WORD x, WORD y, WORD w, WORD h)
{
    if (x < boxX0) boxX0 = x;
    if (y < boxY0) boxY0 = y;
    if (x + w > boxX1) boxX1 = x + w;
    if (y + h > boxY1) boxY1 = y + h;
    boxArea += (ULONG)w * h;
}

/* A Bob the pass draws */
static inline BOOL bob_shown(const struct VSprite *vs)
{
    return !(vs->Flags & VSPRITE) && vs->VSBob && vs->Width > 0 && vs->Height > 0 && vs->ImageData;
}

/* Room for the box, which changes with every step of a drag: some to spare,
 * and never smaller than before, so as not to allocate each time. */
static BOOL hidden_room(WORD w, WORD h)
{
    w = (w + 63) & ~63;
    h = (h + 63) & ~63;
    if (hidden.bm && w < hidden.bmW)
        w = hidden.bmW;
    if (hidden.bm && h < hidden.bmH)
        h = hidden.bmH;
    return save_room(&hidden, passRp, w, h);
}

/* Chooses where the pass draws: the hidden bitmap, if the box of all it
 * changes is an eighth of the screen at most, or a few times the Bobs' own
 * area (else more would be copied than drawn), and there is the memory; or
 * rp. Out of line and without a blit: nothing of it is on the stack under one. */
static void __attribute__((noinline)) hidden_choose(void)
{
    struct VSprite *vs;
    ULONG i;

    to = passRp;
    toX = toY = 0;
    boxW = boxH = 0;
    boxX0 = boxY0 = 32767;
    boxX1 = boxY1 = -32768;
    boxArea = 0;
    for (i = 0; i < savedN; i++)
        if (saved[i].rp == passRp && saved[i].valid)
            box_add(saved[i].x, saved[i].y, saved[i].w, saved[i].h);
    for (vs = passGi->gelHead->NextVSprite; vs && vs != passGi->gelTail; vs = vs->NextVSprite)
        if (bob_shown(vs) && !(vs->VSBob->Flags & BOBSAWAY))
            box_add(vs->X, vs->Y, vs->Width * 16, vs->Height);
    if (!boxArea || boxX1 - boxX0 > 4096 || boxY1 - boxY0 > 4096)
        return;
    i = (ULONG)(boxX1 - boxX0) * (boxY1 - boxY0);
    if ((i > (ULONG)passRp->BitMap->BytesPerRow * passRp->BitMap->Rows && i / HIDDEN_MOST > boxArea) ||
        !hidden_room(boxX1 - boxX0, boxY1 - boxY0))
        return;
    boxW = boxX1 - boxX0;
    boxH = boxY1 - boxY0;
    to = &hidden.srp;
    toX = boxX0;
    toY = boxY0;
}

/* Every Bob of rp off: backgrounds back, last drawn first. */
static void __attribute__((noinline)) bobs_off(void)
{
    ULONG i;
    for (i = savedN; i-- > 0; )
        if (saved[i].rp == passRp && saved[i].valid) {
            clip_blit(&saved[i].srp, 0, 0, to, saved[i].x - toX, saved[i].y - toY, saved[i].w, saved[i].h);
            saved[i].valid = FALSE;
        }
    /* free this rp's slots for the new frame (the bitmaps stay for reuse) */
    for (i = 0; i < savedN; i++)
        if (saved[i].rp == passRp)
            saved[i].rp = NULL;
    while (savedN && !saved[savedN - 1].rp)
        savedN--;
}

/* A free slot for the background under vs, NULL without the memory. Without
 * its blit, and out of line, for the stack. */
static struct Saved * __attribute__((noinline)) bob_slot(struct VSprite *vs)
{
    struct Saved *s;
    ULONG i;
    for (i = 0; i < savesMax && saved[i].rp; i++)
        ;
    if (i == savesMax && !saves_grow())
        return NULL;
    s = &saved[i];
    if (!save_room(s, passRp, vs->Width * 16, vs->Height))
        return NULL;
    s->rp = passRp;
    s->x = vs->X; s->y = vs->Y; s->w = vs->Width * 16; s->h = vs->Height;
    s->valid = TRUE;
    if (i >= savedN)
        savedN = i + 1;
    vs->Flags |= BACKSAVED;
    return s;
}

/* The Bobs on the list drawn, in its order. */
static void __attribute__((noinline)) bobs_on(void)
{
    struct VSprite *vs, *next;

    for (vs = passGi->gelHead->NextVSprite; vs && vs != passGi->gelTail; vs = next) {
        struct Bob *b = vs->VSBob;
        next = vs->NextVSprite;
        if (!bob_shown(vs))
            continue;
        if (b->Flags & BOBSAWAY) {
            /* RemBob: off the list, and the program told it is gone */
            vs->PrevVSprite->NextVSprite = vs->NextVSprite;
            vs->NextVSprite->PrevVSprite = vs->PrevVSprite;
            b->Flags = (b->Flags & ~(BOBSAWAY | BDRAWN)) | BOBNIX;
            continue;
        }
        if (vs->Flags & SAVEBACK) {
            struct Saved *s = bob_slot(vs);
            if (!s)
                continue;            /* drawn, it could never be taken off */
            clip_blit(to, s->x - toX, s->y - toY, &s->srp, 0, 0, s->w, s->h);
        }
        bob_bitmap(vs, &img);
        bob_draw(to, vs->X - toX, vs->Y - toY, vs->Width * 16, vs->Height,
                 (vs->Flags & OVERLAY) && b->ImageShadow ? (PLANEPTR)b->ImageShadow : NULL);
        vs->OldX = vs->X;
        vs->OldY = vs->Y;
        b->Flags |= BDRAWN;
    }
}

/* The box from rp to the hidden bitmap, and back: all the screen shows of a pass. */
static void __attribute__((noinline)) box_take(void)
{
    if (boxW)
        clip_blit(passRp, toX, toY, to, 0, 0, boxW, boxH);
}
static void __attribute__((noinline)) box_show(void)
{
    if (boxW)
        clip_blit(to, 0, 0, passRp, toX, toY, boxW, boxH);
}

/* DrawGList(rp a1, vp a0) */
LONG h_DrawGList(struct Regs *r)
{
    struct RastPort *drp = (struct RastPort *)r->a[1];

    if (!drp || !drp->BitMap || !pbm_get(drp->BitMap) || !gelReady)
        return 0;                    /* not ours: the ROM's GELs        */
    if (!drp->GelsInfo || !drp->GelsInfo->gelHead)
        return 1;
    /* every Bob off, then those on the list drawn again */
    ObtainSemaphore(&gelLock);
    passRp = drp;
    passGi = drp->GelsInfo;
    hidden_choose();
    box_take();
    bobs_off();
    bobs_on();
    box_show();
    if (!savedN) {
        saves_shrink();
        hidden_free();
    }
    ReleaseSemaphore(&gelLock);
    return 1;
}

/* RemIBob(bob a0, rp a1, vp a2): the Bob off the screen and off the list
 * at once. The ROM's RemIBob walks the gels' ClearPath/DrawPath chains,
 * which its own DrawGList keeps and ours never touches, and restores the
 * Bob's SaveBuffer with the blitter - on one of our bitmaps that walked
 * garbage for ever (issue #22: Workbench calls it when a dragged icon is
 * dropped where it can't go, the screen's title bar). Here: the Bob is
 * unlinked, and the DrawGList pass puts every background back and draws
 * the Bobs that remain, which is what the ROM's does. */
/* Unlinks the Bob under gelLock, out of line: h_RemIBob keeps nothing
 * across it and ends in a tail call, so the deepest blit chain (right at
 * the stack budget, tests/stack_audit.sh) is h_DrawGList's, not deeper. */
static void __attribute__((noinline)) bob_unlink(struct Bob *b)
{
    struct VSprite *vs = b->BobVSprite;
    ObtainSemaphore(&gelLock);
    if (vs->PrevVSprite && vs->NextVSprite) {      /* on a gel list: off it */
        vs->PrevVSprite->NextVSprite = vs->NextVSprite;
        vs->NextVSprite->PrevVSprite = vs->PrevVSprite;
    }
    vs->NextVSprite = vs->PrevVSprite = NULL;
    b->Flags = (b->Flags & ~(BOBSAWAY | BDRAWN)) | BOBNIX;
    ReleaseSemaphore(&gelLock);
}

LONG h_RemIBob(struct Regs *r)
{
    struct Bob *b = (struct Bob *)r->a[0];
    struct RastPort *rp = (struct RastPort *)r->a[1];

    if (!rp || !rp->BitMap || !pbm_get(rp->BitMap) || !gelReady)
        return 0;
    if (b && b->BobVSprite)
        bob_unlink(b);
    return h_DrawGList(r);           /* the pass: backgrounds back, the rest redrawn */
}
