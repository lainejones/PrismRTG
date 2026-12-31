/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones
 * Copyright (C) 2026 Stefan Reinauer */
/*
 * bitmap.c - Prism's chunky bitmaps (see prismint.h) and the AllocBitMap,
 * FreeBitMap and GetBitMapAttr patches.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <graphics/gfx.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/dos.h>
#include <string.h>
#include "prismint.h"
#include "damage.h"

struct PBitMap *pbmTable[PBM_MAX];     /* pbm_get (prismint.h) reads it inline */
volatile ULONG pixelGen;               /* prismint.h */
#define table pbmTable
static ULONG used;

ULONG pbm_count(void)
{
    return used;
}

BOOL pbm_live(const struct PBitMap *p)
{
    UWORD i;
    for (i = 0; i < PBM_MAX; i++)
        if (table[i] == p)
            return TRUE;
    return FALSE;
}

/* ---- VRAM paging -----------------------------------------------------
 *
 * 2 MB of VRAM holds a few screens at most. Any Prism bitmap can live in
 * VRAM or fast RAM, and moves under `lock` (all drawing holds it). A
 * bitmap the card shows, or one a cgx client has locked, stays put. */

static ULONG pbm_bytes(struct PBitMap *p)
{
    return p->bpr * p->h;
}

/* VRAM for `size` bytes, evicting least recently shown bitmaps (never
 * `keep`, never one the card shows) until it fits. Caller holds lock. */
LONG vram_get_size(struct PrismCard *c, ULONG size, UBYTE fmt, ULONG pitch, UWORD w, UWORD h,
                   struct PBitMap *keep)
{
    LONG off;

    while ((off = vram_alloc(c,size,fmt,pitch,w,h)) < 0) {
        struct PBitMap *v = NULL;
        UWORD i;
        for (i = 0; i < PBM_MAX; i++) {
            struct PBitMap *q = table[i];
            if (q && q->card == c && q != keep && q->inVram && !q->locks && !pbm_is_shown(q) &&
                (!v || q->lastShown < v->lastShown))
                v = q;
        }
        if (!v || !pbm_to_fast(v))
            return -1;
    }
    return off;
}

static LONG vram_get(struct PBitMap *p, struct PBitMap *keep)
{
    return vram_get_size(p->card, pbm_bytes(p), p->fmt, p->bpr, p->w, p->h, keep);
}

BOOL pbm_to_fast(struct PBitMap *p)
{
    struct PrismBoard *B = p->bd;
    ULONG size = pbm_bytes(p);
    APTR mem;

    if (!p->inVram)
        return TRUE;
    if (p->locks && !(B->flags & PBF_SHADOW)) return FALSE;
    if ((B->flags & PBF_SHADOW) && p->mem) {
        vram_free(p->card, p->vramOff);
        p->inVram = FALSE;
        if (p->uploaded) FreeVec(p->uploaded);
        p->uploaded = NULL;
        p->uploadValid = FALSE;
        return TRUE;
    }
    if (!(mem = AllocVec(size, MEMF_ANY)))
        return FALSE;
    if (B->waitBlit)
        B->waitBlit(B);
    CopyMem(p->pix, mem, size);
    vram_free(p->card, p->vramOff);
    p->mem = mem;
    p->pix = mem;
    p->inVram = FALSE;
    dbg("vram: %ux%u x%u out to fast RAM\n", p->w, p->h, p->bpp);
    return TRUE;
}

BOOL pbm_to_vram(struct PBitMap *p)
{
    struct PrismBoard *B = p->bd;
    ULONG size = pbm_bytes(p);
    LONG off;

    if (p->inVram)
        return TRUE;
    if (((p->locks || p->direct) && !(B->flags & PBF_SHADOW)) ||
        (off = vram_get(p, p)) < 0)
        return FALSE;
    if (B->waitBlit)
        B->waitBlit(B);
    if (B->flags & PBF_SHADOW) {
        p->inVram = TRUE; p->vramOff = off; p->uploadValid = FALSE;
        if (pbm_upload(p)) return TRUE;
        pbm_to_fast(p);
        return FALSE;
    }
    CopyMem(p->mem, B->vram + off, size);
    FreeVec(p->mem);
    p->mem = NULL;
    p->inVram = TRUE;
    p->vramOff = off;
    p->pix = B->vram + off;
    dbg("vram: %ux%u x%u into VRAM +%lx\n", p->w, p->h, p->bpp, (ULONG)off);
    return TRUE;
}

/* ---- a bitmap to VRAM 0 (screen dragging by the card's split) ------- */

/* len bytes inside VRAM from src to dst on the blitter, as rows of up to
 * 2048 bytes (the smallest Cirrus limit), at most `chunk` bytes a blit so
 * an overlapping move to a lower address copies nothing it hasn't read. */
static void vram_move(struct PrismBoard *B, ULONG src, ULONG dst, ULONG len, ULONG chunk)
{
    ULONG wb = 2048, o = 0;
    if (chunk < wb) wb = chunk & ~3UL;
    while (o < len) {
        ULONG n = len - o, rows;
        if (n > chunk) n = chunk;
        rows = n / wb;
        if (B->blitMaxRows && rows > B->blitMaxRows) rows = B->blitMaxRows;
        if (rows) {
            B->copyBetween(B, src + o, wb, dst + o, wb, (UWORD)wb, (UWORD)rows);
            o += rows * wb;
        } else {
            B->copyBetween(B, src + o, n, dst + o, n, (UWORD)n, 1);
            o += n;
        }
    }
}

static BOOL movable(const struct PBitMap *p)
{
    return p && p->inVram && !p->locks && !p->direct;
}

/* Exchange the VRAM of two bitmaps of the same size (their blocks keep
 * their places in the allocator, only the owners change), through a free
 * piece of VRAM. */
static BOOL pbm_swap_vram(struct PBitMap *a, struct PBitMap *b)
{
    struct PrismCard *c = a->card;
    struct PrismBoard *B = a->bd;
    ULONG size = pbm_bytes(a), largest, t, o, n;
    LONG tmp;
    UBYTE *pix;
    if (!movable(a) || !movable(b) || b->card != c || pbm_bytes(b) != size) return FALSE;
    vram_free_bytes(c, &largest);
    if (largest > 65536) largest = 65536;
    largest &= ~2047UL;
    if (largest < 2048 || (tmp = vram_alloc(c, largest, PF_CLUT8, 2048, 2048, largest / 2048)) < 0)
        return FALSE;
    t = (ULONG)tmp;
    if (B->waitBlit) B->waitBlit(B);
    for (o = 0; o < size; o += n) {
        n = size - o > largest ? largest : size - o;
        vram_move(B, a->vramOff + o, t, n, n);
        vram_move(B, b->vramOff + o, a->vramOff + o, n, n);
        vram_move(B, t, b->vramOff + o, n, n);
    }
    vram_free(c, t);
    o = a->vramOff; a->vramOff = b->vramOff; b->vramOff = o;
    pix = a->pix; a->pix = b->pix; b->pix = pix;
    dbg("vram: %ux%u x%u swapped with the bitmap at +%lx\n", a->w, a->h, a->bpp, (ULONG)b->vramOff);
    return TRUE;
}

/* Put bitmap f at VRAM offset 0, where the card's split shows the front
 * screen from (present.c split_try). Lock held. The bitmap at 0 of the
 * same size swaps places with it; otherwise whatever is in the way goes to
 * fast RAM and f moves down. FALSE: nothing could be done (locked or
 * direct bitmaps, a board with its own allocator, no blitter), f stays. */
BOOL pbm_to_vram0(struct PBitMap *f)
{
    struct PrismCard *c = f->card;
    struct PrismBoard *B = f->bd;
    ULONG size = pbm_bytes(f), old = f->vramOff;
    LONG off;
    UWORD i;
    if (!movable(f) || !B->copyBetween || (B->ops && B->ops->allocate) || (B->flags & PBF_SHADOW))
        return FALSE;
    if (!old) return TRUE;
    for (i = 0; i < PBM_MAX; i++)
        if (table[i] && table[i] != f && table[i]->card == c && table[i]->inVram && !table[i]->vramOff &&
            pbm_swap_vram(f, table[i]))
            return TRUE;
    /* f partly inside [0, size): moving it down would overlap itself */
    if (old < size) return FALSE;
    /* the bitmaps in [0, size) out of the way */
    for (i = 0; i < PBM_MAX; i++) {
        struct PBitMap *q = table[i];
        if (q && q != f && q->card == c && q->inVram && q->vramOff < size &&
            (pbm_is_shown(q) || !pbm_to_fast(q)))
            return FALSE;
    }
    if ((off = vram_alloc(c, size, f->fmt, f->bpr, f->w, f->h)) != 0) {
        if (off > 0) vram_free(c, (ULONG)off);
        return FALSE;                                     /* something else sits at 0 */
    }
    if (B->waitBlit) B->waitBlit(B);
    vram_move(B, old, 0, size, 65536);
    vram_free(c, old);
    f->vramOff = 0;
    f->pix = B->vram;
    dbg("vram: %ux%u x%u moved from +%lx to 0\n", f->w, f->h, f->bpp, old);
    return TRUE;
}

/* A driver's format change may rebuild its VRAM pool. Shadow pointers stay
 * valid even for locked/direct bitmaps while their device storage is freed. */
BOOL pbm_prepare_mode(struct PrismCard *c)
{
    UWORD i;
    if (!(c->b->flags & PBF_REINIT)) return TRUE;
    if (!(c->b->flags & PBF_SHADOW)) return FALSE;
    for (i=0;i<PBM_MAX;i++)
        if (table[i] && table[i]->card == c && table[i]->inVram && !pbm_to_fast(table[i])) return FALSE;
    return TRUE;
}

/* ---- the chip plane ---------------------------------------------------
 *
 * The Planes[] of every Prism bitmap point at one plane of chip RAM, which
 * all of them share: one each took w * h / 8 bytes, and clearing it at chip
 * RAM's speed was nearly all the time of making a bitmap (13 ms for 890x800
 * on a PiStorm).
 * A bitmap too large for it gets a larger plane, which the next ones share.
 * Those made before keep theirs, as copies of their struct BitMap have its
 * address (Screen->BitMap); it goes with the last of them. */
static struct ChipPlane {
    struct ChipPlane *next;
    struct BitMap    *bm;
    ULONG             bytes;
    ULONG             users;
} *planes;

static struct BitMap *plane_get(UWORD w, UWORD h)
{
    ULONG bytes = (((ULONG)w + 15) >> 4) * 2 * h;
    struct ChipPlane *c, *best = NULL;

    Forbid();
    for (c = planes; c; c = c->next)
        if (!best || c->bytes > best->bytes)
            best = c;
    if (best && best->bytes >= bytes) {
        best->users++;
        Permit();
        return best->bm;
    }
    Permit();
    if (!(c = AllocVec(sizeof(*c), MEMF_PUBLIC)))
        return NULL;
    if (!(c->bm = AllocBitMap(w, h, 1, BMF_CLEAR, NULL))) {
        FreeVec(c);
        return NULL;
    }
    c->bytes = bytes;
    c->users = 1;
    Forbid();
    c->next = planes;
    planes = c;
    Permit();
    return c->bm;
}

static void plane_put(const struct BitMap *bm)
{
    struct ChipPlane **at, *c;

    Forbid();
    for (at = &planes; (c = *at) && c->bm != bm; at = &c->next)
        ;
    if (c && !--c->users)
        *at = c->next;
    else
        c = NULL;
    Permit();
    if (c) {
        blit_settle();
        FreeBitMap(c->bm);
        FreeVec(c);
    }
}

/* A chip plane in use, by its address */
static BOOL plane_shared(PLANEPTR pl)
{
    struct ChipPlane *c;

    Forbid();
    for (c = planes; c && c->bm->Planes[0] != pl; c = c->next)
        ;
    Permit();
    return c != NULL;
}

struct PBitMap *pbm_new(struct PrismCard *c, UWORD w, UWORD h, UBYTE depth, UBYTE format,
                        UWORD *penTab, BOOL vram, BOOL clear)
{
    static UWORD lastSlot = PBM_MAX - 1;
    struct PrismBoard *B = c->b;
    struct PBitMap *p;
    ULONG size;
    UWORD i, slot = PBM_MAX;

    if (!w || !h || !depth || depth > 8 || format >= PF_COUNT)
        return NULL;
    if (!(p = AllocVec(sizeof(*p), MEMF_PUBLIC | MEMF_CLEAR)))
        return NULL;
    p->card = c;
    p->bd = B;
    p->w = w;
    p->h = h;
    p->depth = depth;
    p->bpp = board_bpp(format);
    p->fmt = format;
    p->penTab = penTab;
    p->bpr = ((ULONG)w * p->bpp + 7) & ~7UL; /* 8-byte rows suit both blitters */
    if (vram && ((B->ops && B->ops->pitch) || B->bytesPerRow)) {
        p->bpr = B->ops && B->ops->pitch ? B->ops->pitch(B,w,h,format) :
                 B->bytesPerRow(B, w, h, p->bpp);
        if (p->bpr < (ULONG)w * p->bpp) {
            FreeVec(p);
            return NULL;
        }
    }
    size = p->bpr * h;
    pbm_fits(p);

    LOCK_FOR(p);
    /* each slot in turn: a stale copy of a freed bitmap's struct has its slot
     * number and the shared plane, so the slot stays empty as long as it can */
    for (i = 0; i < PBM_MAX; i++) {
        UWORD s = (lastSlot + 1 + i) % PBM_MAX;
        if (!table[s]) { lastSlot = slot = s; break; }
    }
    if (slot < PBM_MAX) {
        table[slot] = p;               /* reserve the slot */
        used++;
        p->index = slot;
    }
    UNLOCK();
    if (slot == PBM_MAX)
        goto fail;

    if (vram) {
        /* VRAM if it fits (evicting hidden bitmaps), else fast RAM until
         * the bitmap is shown */
        LONG off;
        LOCK_FOR(p);
        /* vram 2 = free VRAM only (off-screen bitmaps never evict) */
        off = (vram == 2) ? vram_alloc(c,pbm_bytes(p),p->fmt,p->bpr,p->w,p->h) : vram_get(p, NULL);
        UNLOCK();
        if (off >= 0) {
            p->inVram = TRUE;
            p->vramOff = off;
            p->pix = B->vram + off;
        }
    }
    if ((B->flags & PBF_PRESENT) || !p->inVram || (B->flags & PBF_SHADOW)) {
        /* A shadow board keeps every bitmap in this memory for good, so it
         * comes from fast RAM only: from any memory, a 1280x720 16-bit
         * Workbench shadow (1.8 MB in one block) that didn't fit a 3 MB
         * A2000's fast RAM took chip RAM, and Workbench hung half drawn with
         * no chip left for its gadgets. Not fitting fails the bitmap, so the
         * screen doesn't open; a machine without fast RAM has only chip. */
        ULONG where = (B->flags & PBF_SHADOW) && AvailMem(MEMF_FAST | MEMF_TOTAL) ?
                      MEMF_FAST : MEMF_ANY;
        if (!(p->mem = AllocVec(size, where | (clear ? MEMF_CLEAR : 0))))
            goto fail;
        p->pix = p->mem;
    }

    /* the planar face: all planes alias the shared chip plane */
    if (!(p->dummy = plane_get(w, h)))
        goto fail;
    if (!(p->bm = AllocVec(sizeof(struct BitMap), MEMF_PUBLIC | MEMF_CLEAR)))
        goto fail;
    InitBitMap(p->bm, depth, w, h);
    for (i = 0; i < depth; i++)
        p->bm->Planes[i] = p->dummy->Planes[0];
    p->bm->Flags = BMF_PRISM;
    p->bm->pad = PBM_PAD_MAGIC | slot;

    if (clear && p->inVram) {
        LOCK_FOR(p);
        if (pbm_hw_fill(p, 1, 0, 0, p->bpr, h, 0) != PR_DONE) {
            memset(p->pix, 0, size);
        }
        UNLOCK();
    }
    return p;

fail:
    pbm_free(p);
    return NULL;
}

void pbm_free(struct PBitMap *p)
{
    if (!p)
        return;
    LOCK_FOR(p);
    if (p->index < PBM_MAX && table[p->index] == p) {
        pbm_gone(p);
        table[p->index] = NULL;
        used--;
    }
    if (p->inVram)
        vram_free(p->card, p->vramOff);
    UNLOCK();
    if (p->dummy) plane_put(p->dummy);
    if (p->bm) FreeVec(p->bm);
    if (p->mem) FreeVec(p->mem);
    if (p->uploaded) FreeVec(p->uploaded);
    FreeVec(p);
}

/* ---- patches -------------------------------------------------------- */

/* AllocBitMap(sizex d0, sizey d1, depth d2, flags d3, friend a0)
 * A bitmap whose friend is a Prism bitmap is made chunky too, so that
 * off-screen buffers (layers' backing store, double buffers) stay in the
 * same format as the screen - when it is as deep as its friend, or asked
 * for with BMF_MINPLANES (MUI's BetterString adds that flag to a friend
 * request when cybergraphics.library is there, to get the friend's
 * format). A shallower one is graphics.library's, a standard planar
 * bitmap: programs may fill such planes themselves. The depth line is
 * Prism's own choice; what other RTG systems do was not looked into. */
LONG h_AllocBitMap(struct Regs *r)
{
    TRACE("AllocBitMap");
    struct PBitMap *f = pbm_get((struct BitMap *)r->a[0]), *p;
    ULONG depth = r->d[2];

    /* a screen Intuition is opening on a Prism mode? */
    if ((p = screen_bitmap_hook(r->d[0], r->d[1], depth, r->d[3]))) {
        r->d[0] = p == PBM_REFUSED ? 0 : (LONG)p->bm;
        return 1;
    }
    if (!r->d[0] || !r->d[1])
        return 0;
    if (depth > 8) depth = 8;           /* pens Intuition-style; pixels per fmt */
    if (!depth) depth = 1;

    /* CyberGraphX-style request for a pixel format: BMF_SPECIALFMT (bit 7)
     * with SHIFT_PIXFMT(fmt) in the top byte. Prism stores LUT8 and the
     * board's 16-bit format; anything else is graphics.library's answer. */
    if (r->d[3] & 0x80) {
        ULONG pf = (ULONG)r->d[3] >> 24;
        UBYTE fmt = pf_from_pixfmt(pf);
        dbg("AllocBitMap special: %ldx%ld pixfmt %lu -> %s\n", r->d[0], r->d[1], pf,
            fmt != PF_COUNT ? "Prism" : "not ours");
        if (fmt == PF_COUNT)
            return 0;
        /* off-screen image buffers in any of these formats; blits to the
         * screen convert */
        p = pbm_new(f ? f->card : &cards[0], r->d[0], r->d[1], depth, fmt,
                    (f && f->fmt == fmt) ? f->penTab : NULL, FALSE, TRUE);
        if (p) {
            p->fmt = fmt;
            p->rgbTab = f ? f->rgbTab : NULL;
            /* A bitmap asked for in a pixel format lives in fast RAM and
             * never moves, and programs written for CyberGraphX and
             * Picasso96 reach into it: Planes[0] is the pixel memory and
             * BytesPerRow its row size there, and they read and write it
             * without LockBitMap (PerfectPaint draws a pattern with
             * RectFill, then picks the bytes up from Planes[0]). With the
             * dummy plane in Planes[0] that ran off the end of a few bytes
             * of chip RAM and took the machine down. The other planes keep
             * the dummy, and nothing planar is ever done to these. */
            if (!p->inVram) {
                p->direct = TRUE;
                /* Every plane, not just the first: with BytesPerRow the
                 * pixel row size, a planar operation that gets past Prism
                 * walks rows * BytesPerRow bytes of each plane - 960 KB of
                 * a 60 KB dummy plane for 800x600 in 16 bits, and the
                 * memory lists behind it (Sudoku, an SDL game, hung the
                 * machine on its next AllocBitMap). Aimed at the pixels,
                 * the worst it can do is scribble on the image. */
                int i;
                for (i = 0; i < 8; i++)
                    p->bm->Planes[i] = p->pix;
                p->bm->BytesPerRow = p->bpr;
            }
        }
        r->d[0] = p ? (LONG)p->bm : 0;
        return 1;
    }
    dbg("AllocBitMap %ldx%ld depth %lu flags %lx friend %s\n", r->d[0], r->d[1], depth,
        (ULONG)r->d[3], f ? "prism" : "-");
    if (!f)
        return 0;
    /* Shallower than the friend: planar. Viaduct (a Bridgeboard's PC
     * screen in a window) asks for a 1-plane bitmap with the screen as
     * friend, refuses it unless GetBitMapAttr says BMF_STANDARD, writes
     * its font into Planes[0] and draws every character from there with
     * BltTemplate. Made chunky, it had no font, and the PC's text came out
     * as whatever memory its unset glyph pointer found. */
    if (depth < f->depth && !(r->d[3] & BMF_MINPLANES))
        return 0;
    /* A displayable bitmap with a screen's bitmap as friend is a buffer
     * for that screen (AllocScreenBuffer): VRAM if it fits, and showable
     * through ChangeVPBitMap. */
    {
        BOOL disp = (r->d[3] & BMF_DISPLAYABLE) && f->owner &&
                    r->d[0] == f->w && r->d[1] == f->h;
        /* other friends go to free VRAM if there is some: blits between
         * them and the screen then run on the card's blitter */
        p = pbm_new(f->card, r->d[0], r->d[1], depth, f->fmt, f->penTab, disp ? 1 : 2, TRUE);
        if (p && disp)
            p->owner = f->owner;
    }
    if (p) {
        p->fmt = f->fmt;
        p->rgbTab = f->rgbTab;
    }
    r->d[0] = p ? (LONG)p->bm : 0;
    return 1;
}

/* FreeBitMap(bm a0) */
LONG h_FreeBitMap(struct Regs *r)
{
    TRACE("FreeBitMap");
    struct BitMap *bm = (struct BitMap *)r->a[0];
    struct PBitMap *p = pbm_get(bm);

    /* only the BitMap pbm_new handed out frees it (not a copy) */
    if (!p || p->bm != bm) {
        /* a copy, or a second FreeBitMap: graphics.library would free the
         * chip plane under all the bitmaps that share it */
        return bm && (bm->Flags & BMF_PRISM) && (bm->pad & 0xf000) == PBM_PAD_MAGIC &&
               plane_shared(bm->Planes[0]);
    }
    pbm_free(p);
    return 1;
}

/* GetBitMapAttr(bm a0, attr d1) */
LONG h_GetBitMapAttr(struct Regs *r)
{
    TRACE("GetBitMapAttr");
    struct PBitMap *p = pbm_get((struct BitMap *)r->a[0]);

    if (!p)
        return 0;
    switch (r->d[1]) {
    case BMA_HEIGHT: r->d[0] = p->h; break;
    case BMA_DEPTH:
        /* A deep bitmap says how deep it really is, as Picasso96 and
         * CyberGraphX bitmaps do: programs (MUI, IBrowse) decide between
         * their palette and true-colour paths on this. Inside Prism it
         * still has `depth` planes' worth of pens. */
        r->d[0] = p->bpp == 1 ? p->depth : p->bpp == 3 ? 24 : p->bpp == 4 ? 32 :
                  (p->fmt == PF_RGB555LE || p->fmt == PF_RGB555BE || p->fmt == PF_BGR555LE) ? 15 : 16;
        break;
    case BMA_WIDTH:
        /* graphics.library answers BytesPerRow * 8: the width rounded up
         * to 16 pixels. Programs size mask planes from it (IBrowse's
         * toolbar: with the exact width here its mask rows were a byte
         * short of what BltMaskBitMapRastPort steps by, and the images
         * came out shredded). */
        r->d[0] = p->direct ? (((ULONG)p->w + 15) & ~15UL) : (ULONG)p->bm->BytesPerRow * 8;
        break;
    case BMA_FLAGS:  r->d[0] = p->inVram ? BMF_DISPLAYABLE : 0; break;
    default:         r->d[0] = 0; break;
    }
    return 1;
}

/* Stable CPU views make application locks independent of aperture changes.
 * Linear boards retain their direct VRAM pointers and pay no copy cost. */
void pbm_surface(const struct PBitMap *p, struct PrismSurface *s)
{
    s->memory=p->pix; s->offset=p->vramOff; s->allocation=p->bpr*p->h;
    s->pitch=p->bpr; s->width=p->w; s->height=p->h;
    s->format=p->fmt; s->bpp=p->bpp; s->flags=p->inVram ? PSF_VRAM : 0;
}
static BOOL pbm_write(struct PBitMap *p,struct PrismSurface *s,ULONG off,
    const UBYTE *data,ULONG count)
{
    struct PrismBoard *B = p->bd;
    if (B->ops && B->ops->write) return B->ops->write(B,s,off,data,count);
    if (B->flags & PBF_BANKED) return FALSE;
    if (B->waitBlit) B->waitBlit(B);
    CopyMem((APTR)data,B->vram+p->vramOff+off,count);
    return TRUE;
}
#define SHADOW_RESERVE (512UL * 1024)
static BOOL upload(struct PBitMap *p, LONG y0, LONG h)
{
    struct PrismBoard *B = p->bd;
    struct PrismSurface s;
    ULONG y, y1;
    if (!p->inVram || !(B->flags & PBF_SHADOW)) return TRUE;
    /* only the rows asked for: the others stay different from VRAM (or
     * from the history) and go up when they are next asked for (the tick
     * asks for all) */
    if (y0 < 0) { h += y0; y0 = 0; }
    if (h <= 0 || y0 >= p->h) return TRUE;
    y1 = (ULONG)y0 + h > p->h ? p->h : (ULONG)y0 + h;
    pbm_surface(p,&s);
    /* The history doubles what a shadowed bitmap costs, and it is only an
     * optimisation: fast RAM only, and only while at least SHADOW_RESERVE
     * of it stays free. Taken from any memory whenever it could be, on a
     * 2 MB A2000 an 800x600 16-bit screen's shadow and history filled chip
     * RAM, and Workbench hung half drawn in the low-memory handlers. */
    if (!p->uploaded && AvailMem(MEMF_FAST) >= s.allocation + SHADOW_RESERVE)
        p->uploaded = AllocVec(s.allocation, MEMF_FAST);
    if (!p->uploaded) {
        /* static: the board lock is held (this runs on any caller's stack).
         * 4 KB a transfer: at 256 bytes, each a WaitBlitter of its own, a
         * 1280x720 16-bit screen took 7200 of them (a Zorro II card, 2 MB A2000) */
        static UBYTE snapshot[4096];
        ULONG off, end=y1*p->bpr;
        /* Low memory still permits presentation, without damage history.
         * Never pass a buffer that clients can change during the transfer. */
        p->uploadValid = FALSE;
        for (off=(ULONG)y0*p->bpr; off<end; off+=sizeof(snapshot)) {
            ULONG count=end-off;
            if (count>sizeof(snapshot)) count=sizeof(snapshot);
            CopyMem(p->pix+off,snapshot,count);
            if (!pbm_write(p,&s,off,snapshot,count)) return FALSE;
        }
        return TRUE;
    }
    if (!p->uploadValid) {
        ULONG first=(ULONG)y0*p->bpr, count=(y1-y0)*p->bpr;
        CopyMem(p->pix+first,p->uploaded+first,count);
        if (!pbm_write(p,&s,first,p->uploaded+first,count)) return FALSE;
        if (!y0 && y1 == p->h) p->uploadValid = TRUE;
        return TRUE;
    }
    for (y=y0; y<y1; y++) {
        ULONG first, count, off=y*p->bpr;
        if (changed_span(p->pix+off,p->uploaded+off,p->bpr,&first,&count)) {
            off += first;
            /* The history is also the transfer snapshot: a direct store
             * into pix while the driver runs remains dirty next time. */
            CopyMem(p->pix+off,p->uploaded+off,count);
            if (!pbm_write(p,&s,off,p->uploaded+off,count)) {
                p->uploadValid = FALSE;
                return FALSE;
            }
        }
    }
    return TRUE;
}
BOOL pbm_upload(struct PBitMap *p)
{
    return upload(p, 0, p->h);
}
BOOL pbm_upload_rows(struct PBitMap *p, LONG y, LONG h)
{
    return upload(p, y, h);
}
static enum PrismResult pbm_result(struct PBitMap *p,enum PrismResult result,
    ULONG xbytes,UWORD y,ULONG rowbytes,UWORD h)
{
    struct PrismBoard *B = p->bd;
    struct PrismSurface s;
    if (result != PR_DECLINED && (B->flags & PBF_SHADOW)) {
        UWORD row;
        pbm_surface(p,&s);
        for (row=0; row<h; row++) {
            ULONG off=(ULONG)(y+row)*p->bpr+xbytes;
            UBYTE *data=p->uploaded ? p->uploaded+off : p->pix+off;
            if (B->ops && B->ops->read ?
                !B->ops->read(B,&s,off,data,rowbytes) :
                (B->flags & PBF_BANKED) != 0) {
                B->flags |= PBF_ACCEL_BROKEN; B->faults++; result=PR_FAILED;
                p->uploadValid=FALSE;
                break;
            }
            if (!B->ops || !B->ops->read)
                CopyMem(B->vram+p->vramOff+off,data,rowbytes);
            /* As with uploads, history comes from the transfer itself,
             * never a CPU view that an unlocked client may have changed. */
            if (p->uploaded) CopyMem(data,p->pix+off,rowbytes);
        }
    }
    if (result == PR_FAILED) dbg("driver: operation failed; acceleration disabled\n");
    return result;
}
/* A fill or copy the card has done on a shadowed bitmap, done again on the
 * CPU in the shadow and its upload history, instead of reading the rows
 * back: over Zorro II a 1280x720 16-bit SetRast read 1.8 MB back at about
 * 2 MB/s. Only with a valid history (the rows were just uploaded, so the
 * shadow equals VRAM there); else pbm_result reads back as before. */
static BOOL mirrorable(const struct PBitMap *p)
{
    return p->uploaded && p->uploadValid;
}
static void mirror_fill(struct PBitMap *p,UBYTE bpp,UWORD x,UWORD y,UWORD w,UWORD h,ULONG c)
{
    UWORD r, i;
    for (r=0; r<h; r++) {
        ULONG off=(ULONG)(y+r)*p->bpr+(ULONG)x*bpp;
        UBYTE *d=p->pix+off;
        switch (bpp) {
        case 1: memset(d,(UBYTE)c,w); break;
        case 2: for (i=0;i<w;i++) ((UWORD *)d)[i]=(UWORD)c; break;
        case 4: for (i=0;i<w;i++) ((ULONG *)d)[i]=c; break;
        default: for (i=0;i<w;i++,d+=3) { d[0]=c>>16; d[1]=c>>8; d[2]=c; } break;
        }
        CopyMem(p->pix+off,p->uploaded+off,(ULONG)w*bpp);
    }
}
static void mirror_copy(struct PBitMap *s,struct PBitMap *d,UWORD sx,UWORD sy,
    UWORD dx,UWORD dy,UWORD w,UWORD h)
{
    ULONG n=(ULONG)w*d->bpp;
    WORD r, r1, step;
    /* bottom-up when a bitmap copies down onto itself */
    if (s==d && dy>sy) { r=h-1; r1=-1; step=-1; } else { r=0; r1=h; step=1; }
    for (; r!=r1; r+=step) {
        ULONG so=(ULONG)(sy+r)*s->bpr+(ULONG)sx*s->bpp, doff=(ULONG)(dy+r)*d->bpr+(ULONG)dx*d->bpp;
        memmove(d->pix+doff,s->pix+so,n);
        CopyMem(d->pix+doff,d->uploaded+doff,n);
    }
}
void pbm_flush_shown(void)
{
    static ULONG flushedGen, idleTicks, gap = 1;
    struct DateStamp t0, t1;
    LONG spent;
    UWORD i;
    BOOL locked = FALSE;
    /* nothing to upload without a shadow board (Picasso II, ZZ9000): no
     * lock, no walk of the table, fifty times a second */
    if (!prism_any_shadow())
        return;
    ObtainSemaphore(&lock);
    for (i=0;i<PBM_MAX;i++) {
        struct PBitMap *q = table[i];
        if (q && q->locks && (q->bd->flags & PBF_SHADOW) && pbm_is_shown(q))
            locked = TRUE;
    }
    /* Comparing a shown 1280x720 16-bit bitmap with its history reads
     * 3.6 MB: every tick, that was all a 68030 did. Only when something
     * may have drawn (pixelGen), while a client holds the bitmap locked
     * and writes into it, and every two seconds for a client that kept
     * its pointer after UnlockBitMap. And no sooner than four times as
     * long as the last comparison took after it: while a program draws
     * without a pause (tmpltest on a 68060: 2.5 of its 3.75 minutes) the
     * screen catches up a few times a second instead. */
    ++idleTicks;
    if ((pixelGen == flushedGen && !locked && idleTicks < 100) || idleTicks < gap) {
        UNLOCK();
        return;
    }
    flushedGen = pixelGen;
    idleTicks = 0;
    DateStamp(&t0);
    for (i=0;i<PBM_MAX;i++) {
        struct PBitMap *q = table[i];
        if (q && (q->bd->flags & PBF_SHADOW) && !(q->bd->flags & PBF_PRESENT) && pbm_is_shown(q))
            if (!pbm_upload(q)) dbg("driver: aperture upload failed\n");
    }
    UNLOCK();
    DateStamp(&t1);
    /* ticks of 1/50 s; a frame of PrismD's loop is about one */
    spent = (t1.ds_Minute - t0.ds_Minute) * 60 * TICKS_PER_SECOND + t1.ds_Tick - t0.ds_Tick;
    gap = spent <= 0 ? 1 : spent > 25 ? 100 : 4 * (ULONG)spent;
}
/* Surface-operation fast path (boards whose drivers only have ops): build
 * the surface here and call the driver directly. The direct-hook fast
 * paths are inline in prismint.h (pbm_fill, pbm_copy). */
#define HW_FAST(p) (HW_OK(p) && (p)->bd->ops)

static inline BOOL hw_rect(const struct PBitMap *p, UWORD x, UWORD y, UWORD w, UWORD h)
{
    return w && h && (ULONG)x + w <= p->w && (ULONG)y + h <= p->h;
}

static inline void hw_surface(const struct PBitMap *p, struct PrismSurface *s)
{
    s->memory = p->pix; s->offset = p->vramOff; s->allocation = p->bpr * p->h;
    s->pitch = p->bpr; s->width = p->w; s->height = p->h;
    s->format = p->fmt; s->bpp = p->bpp; s->flags = PSF_VRAM;
}

static inline enum PrismResult hw_finish(struct PrismBoard *B, enum PrismResult r)
{
    if (r == PR_DONE || r == PR_DECLINED)
        return r;
    B->faults++;
    if (r == PR_RETRY)
        return r;
    B->flags |= PBF_ACCEL_BROKEN;
    dbg("driver: operation failed; acceleration disabled\n");
    return PR_FAILED;
}

enum PrismResult pbm_hw_fill(struct PBitMap *p,UBYTE bpp,UWORD x,UWORD y,UWORD w,UWORD h,ULONG c)
{
    struct PrismBoard *B = p->bd;
    struct PrismSurface s;
    if (HW_FAST(p) && B->ops->fill && bpp == p->bpp && bpp != 1 && hw_rect(p,x,y,w,h)) {
        hw_surface(p,&s);
        return hw_finish(B,B->ops->fill(B,&s,x,y,w,h,c));
    }
    if ((B->flags & PBF_PRESENT) || !p->inVram || !pbm_upload_rows(p,y,h)) return PR_DECLINED;
    pbm_surface(p,&s);
    if (bpp==1 && p->bpp!=1) {
        if (B->flags & PBF_SHADOW) return PR_DECLINED;
        s.format=PF_CLUT8; s.bpp=1; s.width=s.pitch;
    }
    else if (bpp!=p->bpp) return PR_DECLINED;
    /* Byte clears include row padding. */
    if (bpp==1) s.width=s.pitch;
    if ((B->flags & PBF_SHADOW) && mirrorable(p) && hw_rect(p,x,y,w,h)) {
        enum PrismResult r=board_fill(B,&s,x,y,w,h,c);
        if (r==PR_DONE) mirror_fill(p,bpp,x,y,w,h,c);
        else if (r!=PR_DECLINED) return pbm_result(p,r,(ULONG)x*bpp,y,(ULONG)w*bpp,h);
        return r;
    }
    return pbm_result(p,board_fill(B,&s,x,y,w,h,c),(ULONG)x*bpp,y,(ULONG)w*bpp,h);
}
enum PrismResult pbm_hw_copy(struct PBitMap *s,struct PBitMap *d,UWORD sx,UWORD sy,
    UWORD dx,UWORD dy,UWORD w,UWORD h)
{
    struct PrismBoard *B = s->bd;
    struct PrismSurface a,b;
    if (d->bd != B)
        return PR_DECLINED;                /* two boards: the CPU copies */
    if (HW_FAST(s) && d->inVram && B->ops->copy && s->fmt == d->fmt &&
        hw_rect(s,sx,sy,w,h) && hw_rect(d,dx,dy,w,h)) {
        hw_surface(s,&a);
        if (s == d)
            return hw_finish(B,B->ops->copy(B,&a,&a,sx,sy,dx,dy,w,h));
        hw_surface(d,&b);
        return hw_finish(B,B->ops->copy(B,&a,&b,sx,sy,dx,dy,w,h));
    }
    if ((B->flags & PBF_PRESENT) || !s->inVram || !d->inVram || !pbm_upload_rows(s,sy,h) ||
        !pbm_upload_rows(d,dy,h)) return PR_DECLINED;
    pbm_surface(s,&a); pbm_surface(d,&b);
    if ((B->flags & PBF_SHADOW) && mirrorable(s) && mirrorable(d) && s->bpp==d->bpp &&
        hw_rect(s,sx,sy,w,h) && hw_rect(d,dx,dy,w,h)) {
        enum PrismResult r=board_copy(B,&a,&b,sx,sy,dx,dy,w,h);
        if (r==PR_DONE) mirror_copy(s,d,sx,sy,dx,dy,w,h);
        else if (r!=PR_DECLINED) return pbm_result(d,r,(ULONG)dx*d->bpp,dy,(ULONG)w*d->bpp,h);
        return r;
    }
    return pbm_result(d,board_copy(B,&a,&b,sx,sy,dx,dy,w,h),(ULONG)dx*d->bpp,dy,(ULONG)w*d->bpp,h);
}
/* A minterm blit (not a copy, not clear/set) between two of the board's
 * VRAM bitmaps of one format, or two rectangles of one that don't overlap:
 * the board's rop where the driver has one. Only the fast path - with the
 * screen shadowed or the compositor on, the CPU path stays the safe one. */
enum PrismResult pbm_hw_rop(struct PBitMap *s,struct PBitMap *d,UWORD sx,UWORD sy,
    UWORD dx,UWORD dy,UWORD w,UWORD h,UBYTE mt)
{
    struct PrismBoard *B = s->bd;
    struct PrismSurface a,b;
    if (d->bd != B || !HW_FAST(s) || !d->inVram || s->fmt != d->fmt ||
        !BOARD_CAN(B, rop) || !hw_rect(s,sx,sy,w,h) || !hw_rect(d,dx,dy,w,h))
        return PR_DECLINED;
    if (s == d && (mt & 0xf0) != 0x50 && sx < dx + w && dx < sx + w && sy < dy + h && dy < sy + h)
        return PR_DECLINED;                /* overlapping inside one bitmap (0x50 reads no source) */
    hw_surface(s,&a);
    if (s == d) b = a; else hw_surface(d,&b);
    return hw_finish(B,B->ops->rop(B,&a,&b,sx,sy,dx,dy,w,h,mt));
}
enum PrismResult pbm_hw_expand(struct PBitMap *p,UWORD x,UWORD y,UWORD w,UWORD h,
    const UBYTE *src,ULONG mod,ULONG fg,ULONG bg,BOOL tr)
{
    struct PrismBoard *B = p->bd;
    struct PrismSurface s;
    if (p->card->textBad & (1 << p->bpp))
        return PR_DECLINED;
    if (HW_FAST(p) && B->ops->expand && src && mod >= ((ULONG)w + 7) / 8 &&
        hw_rect(p,x,y,w,h)) {
        hw_surface(p,&s);
        return hw_finish(B,B->ops->expand(B,&s,x,y,w,h,src,mod,fg,bg,tr));
    }
    if ((B->flags & PBF_PRESENT) || !p->inVram || !pbm_upload_rows(p,y,h)) return PR_DECLINED;
    pbm_surface(p,&s);
    return pbm_result(p,board_expand(B,&s,x,y,w,h,src,mod,fg,bg,tr),(ULONG)x*p->bpp,y,(ULONG)w*p->bpp,h);
}
enum PrismResult pbm_hw_line(struct PBitMap *p,WORD x,WORD y,WORD dx,WORD dy,ULONG c)
{
    struct PrismBoard *B = p->bd;
    struct PrismSurface s;
    if ((B->flags & PBF_PRESENT) || !p->inVram ||
        !pbm_upload_rows(p,dy<0 ? y+dy : y,dy<0 ? 1-dy : dy+1)) return PR_DECLINED;
    pbm_surface(p,&s);
    return pbm_result(p,board_line(B,&s,x,y,dx,dy,c),
        (ULONG)(dx<0 ? x+dx : x)*p->bpp,dy<0 ? y+dy : y,
        (ULONG)(dx<0 ? 1-dx : dx+1)*p->bpp,dy<0 ? 1-dy : dy+1);
}
/* DrawEllipse: the part in x0..x1, y0..y1 (the piece of the bitmap being drawn) */
enum PrismResult pbm_hw_ellipse(struct PBitMap *p,WORD cx,WORD cy,WORD a,WORD b,
    WORD x0,WORD y0,WORD x1,WORD y1,ULONG c)
{
    struct PrismBoard *B = p->bd;
    struct PrismSurface s;
    if ((B->flags & PBF_PRESENT) || !p->inVram || a < 0 || b < 0 || x0 < 0 || y0 < 0 ||
        x1 < x0 || y1 < y0 || !BOARD_CAN(B, ellipse) || !pbm_upload_rows(p,y0,y1-y0+1))
        return PR_DECLINED;
    pbm_surface(p,&s);
    return pbm_result(p,board_ellipse(B,&s,cx,cy,(UWORD)a,(UWORD)b,(UWORD)x0,(UWORD)y0,(UWORD)x1,(UWORD)y1,c),
        (ULONG)x0*p->bpp,y0,(ULONG)(x1-x0+1)*p->bpp,y1-y0+1);
}
/* BitMapScale's repeated rows: k rows y0, y0+n, y0+2n, ... each copied to
 * the n-1 rows below it, by n-1 board copies inside one view of the
 * bitmap whose rows are n rows long: in it row i holds bitmap rows
 * y0+i*n .. y0+i*n+n-1 side by side, so bitmap row y0+i*n+j is at x + j
 * rows' width. One surface, two rectangles that never overlap, as the copy
 * contract asks. Direct VRAM only: shadowed or composited screens keep the
 * CPU path. */
enum PrismResult pbm_hw_copy_rows(struct PBitMap *p,UWORD x,UWORD w,UWORD y0,UWORD n,UWORD k)
{
    struct PrismBoard *B = p->bd;
    struct PrismSurface v;
    ULONG pitch = (ULONG)p->bpr * n, rowpix;
    UWORD j;
    if (!HW_FAST(p) || !B->ops->copy || !p->bpp || p->bpr % p->bpp || n < 2 || !k || !w ||
        (ULONG)x + w > p->w || (ULONG)y0 + (ULONG)n * k > p->h || pitch / p->bpp > 0xFFFF)
        return PR_DECLINED;
    rowpix = p->bpr / p->bpp;
    hw_surface(p,&v);
    v.memory = p->pix ? p->pix + (ULONG)y0 * p->bpr : NULL;
    v.offset = p->vramOff + (ULONG)y0 * p->bpr;
    v.pitch = pitch; v.width = (UWORD)(pitch / p->bpp); v.height = k;
    v.allocation = pitch * k;
    for (j = 1; j < n; j++) {
        enum PrismResult r = board_copy(B,&v,&v,x,0,(UWORD)(x + j * rowpix),0,w,k);
        if (r != PR_DONE)
            return j == 1 ? r : PR_FAILED;   /* part done: the caller redraws them all */
    }
    return PR_DONE;
}
/* RectFill with an area pattern: one clip rectangle (board_pattern checks the pattern) */
enum PrismResult pbm_hw_pattern(struct PBitMap *p,UWORD x,UWORD y,UWORD w,UWORD h,
    const UWORD *rows,UWORD nrows,UWORD xoff,UWORD yoff,ULONG fg,ULONG bg,BOOL tr)
{
    struct PrismBoard *B = p->bd;
    struct PrismSurface s;
    if ((B->flags & PBF_PRESENT) || !p->inVram || !BOARD_CAN(B, pattern) || !pbm_upload_rows(p,y,h))
        return PR_DECLINED;
    pbm_surface(p,&s);
    return pbm_result(p,board_pattern(B,&s,x,y,w,h,rows,nrows,xoff,yoff,fg,bg,tr),
        (ULONG)x*p->bpp,y,(ULONG)w*p->bpp,h);
}
/* A rectangle blended into d with one alpha: from s (a VRAM bitmap of d's
 * format, or d itself with the rectangles apart) or, s NULL, with the
 * colour c (0x00RRGGBB). Only the fast path, as pbm_hw_rop: the card reads
 * the destination, so it must be what is in VRAM. */
enum PrismResult pbm_hw_blend(struct PBitMap *d,struct PBitMap *s,UWORD sx,UWORD sy,
    UWORD dx,UWORD dy,UWORD w,UWORD h,ULONG c,UBYTE alpha)
{
    struct PrismBoard *B = d->bd;
    struct PrismSurface a,b;
    if (!HW_FAST(d) || d->bpp < 2 || !BOARD_CAN(B, blend) || !hw_rect(d,dx,dy,w,h))
        return PR_DECLINED;
    hw_surface(d,&b);
    if (!s)
        return board_blend(B,&b,NULL,0,0,dx,dy,w,h,c,alpha);
    if (s->bd != B || !s->inVram || s->fmt != d->fmt || !hw_rect(s,sx,sy,w,h))
        return PR_DECLINED;
    if (s == d) a = b; else hw_surface(s,&a);
    return board_blend(B,&b,&a,sx,sy,dx,dy,w,h,c,alpha);
}
enum PrismResult pbm_hw_planar(const struct PrismPlanar *src,struct PBitMap *p,
    UWORD sx,UWORD sy,UWORD dx,UWORD dy,UWORD w,UWORD h,UBYTE mt,UBYTE mask)
{
    struct PrismBoard *B = p->bd;
    struct PrismSurface d;
    if ((B->flags & PBF_PRESENT) || !p->inVram || !B->ops || !B->ops->planar || !pbm_upload_rows(p,dy,h)) return PR_DECLINED;
    pbm_surface(p,&d);
    return pbm_result(p,board_planar(B,src,&d,sx,sy,dx,dy,w,h,mt,mask),
        (ULONG)dx*p->bpp,dy,(ULONG)w*p->bpp,h);
}
enum PrismResult pbm_hw_planar_mask(const struct PrismPlanar *src,struct PBitMap *p,
    UWORD sx,UWORD sy,UWORD dx,UWORD dy,UWORD w,UWORD h,UBYTE mask,const UBYTE *mplane,ULONG mbpr)
{
    struct PrismBoard *B = p->bd;
    struct PrismSurface d;
    if ((B->flags & PBF_PRESENT) || !p->inVram || !BOARD_CAN(B, planarMask) || !pbm_upload_rows(p,dy,h))
        return PR_DECLINED;
    pbm_surface(p,&d);
    return pbm_result(p,board_planar_mask(B,src,&d,sx,sy,dx,dy,w,h,mask,mplane,mbpr),
        (ULONG)dx*p->bpp,dy,(ULONG)w*p->bpp,h);
}

/* COMPLEMENT over a rectangle inside the bitmap: on the card where it has
 * a rop (minterm 0x50, the rectangle as its own source). At 32 bits by the
 * CPU, a long a pixel, as the card would invert the unused byte too
 * (cgx.c's fill_cb). FALSE: the caller does it. Here and not in render.c
 * because there it moved the drawing code in the 68030's cache: 8-bit
 * lines lost 1.4 % (measured 2026-12-23). */
BOOL pbm_invert(struct PBitMap *p, WORD x, WORD y, WORD w, WORD h)
{
    if (p->bpp == 4) {
        ULONG m = p->fmt == PF_ARGB32 ? 0x00ffffffUL : 0xffffff00UL;
        for (; h > 0; h--, y++) {
            ULONG *l = (ULONG *)(p->pix + (ULONG)y * p->bpr) + x;
            WORD n;
            for (n = w; n > 0; n--, l++) *l = ~*l & m;
        }
        return TRUE;
    }
    return (LONG)w * h >= 64 && pbm_hw_rop(p, p, x, y, x, y, w, h, 0x50) == PR_DONE;
}
