/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones
 * Copyright (C) 2026 Stefan Reinauer */
/* AllocBitMap with a Prism friend (bitmap.c's h_AllocBitMap): which
 * requests Prism makes chunky like the friend, and which it leaves to
 * graphics.library as standard planar bitmaps. Viaduct asks for a 1-plane
 * font bitmap with the screen as friend and needs BMF_STANDARD back. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <exec/types.h>
#include <exec/memory.h>
#include <graphics/gfx.h>
#include <proto/exec.h>
#include <proto/graphics.h>

/* graphics.library: the planar dummy behind every Prism bitmap */
static ULONG planarAllocs;
static void mock_InitBitMap(struct BitMap *bm, LONG depth, LONG w, LONG h)
{
    memset(bm, 0, sizeof(*bm));
    bm->Depth = depth;
    bm->BytesPerRow = ((w + 15) >> 4) * 2;
    bm->Rows = h;
}
static struct BitMap *mock_AllocBitMap(ULONG w, ULONG h, ULONG depth, ULONG flags,
                                       const struct BitMap *friend)
{
    struct BitMap *bm = AllocVec(sizeof(*bm), MEMF_CLEAR);
    (void)flags;
    assert(!friend && depth == 1);      /* only Prism's own dummy plane */
    mock_InitBitMap(bm, depth, w, h);
    bm->Planes[0] = AllocVec((ULONG)bm->BytesPerRow * h, MEMF_CLEAR);
    planarAllocs++;
    return bm;
}
static void mock_FreeBitMap(struct BitMap *bm)
{
    if (!bm)
        return;
    FreeVec(bm->Planes[0]);
    FreeVec(bm);
}
#undef AllocBitMap
#undef InitBitMap
#undef FreeBitMap
#define AllocBitMap mock_AllocBitMap
#define InitBitMap mock_InitBitMap
#define FreeBitMap mock_FreeBitMap
#include "../src/bitmap.c"

struct PrismBoard board;
struct PrismCard cards[MAX_CARDS] = { { &board, 0, 0 } };
struct SignalSemaphore lock;
struct GfxBase *GfxBase = NULL; /* not common: keeps libnix from auto-opening it */
struct PBitMap *mirSrc, *swOn;
volatile ULONG prismActivity;

void dbg(const char *fmt, ...) { (void)fmt; }
void blit_settle(void) {}
void mon2_mark(WORD x0, WORD y0, WORD x1, WORD y1) { (void)x0; (void)y0; (void)x1; (void)y1; }
void sw_hide(void) {}
volatile UBYTE swBack;
void sw_back(void) {}
BOOL pbm_is_shown(struct PBitMap *p) { (void)p; return FALSE; }
void pbm_gone(struct PBitMap *p) { (void)p; }
struct PBitMap *screen_bitmap_hook(ULONG w, ULONG h, ULONG d, ULONG f)
{ (void)w; (void)h; (void)d; (void)f; return NULL; }
LONG vram_alloc(struct PrismCard *c, ULONG size, UBYTE format, ULONG pitch, UWORD w, UWORD h)
{ (void)c; (void)size; (void)format; (void)pitch; (void)w; (void)h; return -1; }
void vram_free(struct PrismCard *c, ULONG off) { (void)c; (void)off; assert(0); }

/* AllocBitMap through the patch: TRUE = Prism answered (*bm its bitmap),
 * FALSE = passed on to graphics.library */
static BOOL alloc(ULONG w, ULONG h, ULONG depth, ULONG flags, struct BitMap *friend,
                  struct BitMap **bm)
{
    struct Regs r;
    LONG handled;
    memset(&r, 0, sizeof(r));
    r.d[0] = w; r.d[1] = h; r.d[2] = depth; r.d[3] = flags;
    r.a[0] = (LONG)friend;
    handled = h_AllocBitMap(&r);
    *bm = handled ? (struct BitMap *)r.d[0] : NULL;
    return handled != 0;
}

/* a Prism bitmap in the friend's format, freed again */
static void chunky(ULONG w, ULONG h, ULONG depth, ULONG flags, struct PBitMap *f)
{
    struct BitMap *bm;
    struct PBitMap *p;
    ULONG n = pbm_count();
    assert(alloc(w, h, depth, flags, f->bm, &bm));
    assert(bm && (p = pbm_get(bm)) && p->bm == bm);
    assert(p->fmt == f->fmt && p->card == f->card && pbm_count() == n + 1);
    pbm_free(p);
    assert(pbm_count() == n);
}

/* graphics.library's: no Prism bitmap made, the call goes on untouched */
static void planar(ULONG w, ULONG h, ULONG depth, ULONG flags, struct PBitMap *f)
{
    struct BitMap *bm;
    ULONG n = pbm_count(), d = planarAllocs;
    assert(!alloc(w, h, depth, flags, f ? f->bm : NULL, &bm));
    assert(pbm_count() == n && planarAllocs == d);
}

int main(void)
{
    struct PBitMap *screen, *deep, *wb16;

    InitSemaphore(&lock);
    /* an 8-bit screen, a 16-bit one (8 planes of pens) and a 16-colour
     * Workbench on an 8-bit mode */
    screen = pbm_new(&cards[0], 160, 120, 8, PF_CLUT8, NULL, FALSE, TRUE);
    deep = pbm_new(&cards[0], 160, 120, 8, PF_RGB565BE, NULL, FALSE, TRUE);
    wb16 = pbm_new(&cards[0], 160, 120, 4, PF_CLUT8, NULL, FALSE, TRUE);
    assert(screen && deep && wb16);

    /* Viaduct's font: 16 x (14 * 256), one plane, cleared, screen as friend */
    planar(16, 14 * 256, 1, BMF_CLEAR, screen);
    planar(16, 14 * 256, 1, BMF_CLEAR, deep);
    /* any depth short of the friend's, displayable or not */
    planar(64, 32, 5, 0, screen);
    planar(64, 32, 7, BMF_DISPLAYABLE, screen);
    planar(64, 32, 2, 0, wb16);
    /* no friend at all */
    planar(64, 32, 8, 0, NULL);

    /* the friend's depth: layers' backing store, screen buffers, MUI */
    chunky(64, 32, 8, 0, screen);
    chunky(64, 32, 8, BMF_CLEAR, deep);
    chunky(64, 32, 4, 0, wb16);
    chunky(64, 32, 8, 0, wb16);
    /* deeper than 8 is 8 planes of pens in the friend's format */
    chunky(64, 32, 16, 0, deep);
    chunky(64, 32, 24, BMF_MINPLANES, deep);
    /* BMF_MINPLANES: like the friend at any depth (gels.c) */
    chunky(64, 32, 1, BMF_MINPLANES, screen);
    chunky(64, 32, 3, BMF_MINPLANES | BMF_CLEAR, deep);
    /* a screen-sized displayable buffer (AllocScreenBuffer) */
    chunky(160, 120, 8, BMF_DISPLAYABLE, screen);

    pbm_free(wb16);
    pbm_free(deep);
    pbm_free(screen);
    assert(pbm_count() == 0);
    puts("friend bitmaps: planar below the friend's depth, chunky at it, passed");
    return 0;
}
