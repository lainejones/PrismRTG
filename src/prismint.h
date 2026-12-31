/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones
 * Copyright (C) 2026 Stefan Reinauer */
/*
 * prismint.h - shared between PrismD's modules (not for clients).
 */
#ifndef PRISMINT_H
#define PRISMINT_H

#include <exec/types.h>
#include <stddef.h>
#include <exec/semaphores.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include "boardops.h"

/* Before the CPU reads or writes planar memory the Amiga's blitter may be
 * working on: wait until the blitter has finished everything queued, not
 * only the blit that is running (render.c). */
void blit_settle(void);

extern struct PrismBoard board;

/* One graphics board PrismD drives (docs/multi-board.md). Card 0's board
 * is `board`; its per-board state in prismd.c is still reached by the old
 * names. */
#define MAX_CARDS 2
struct PrismCard {
    struct PrismBoard *b;               /* the driver's hooks, VRAM, limits  */
    UBYTE textBad;                      /* bit n: blitter text wrong at n bytes/pixel */
    UBYTE index;                        /* 0 or 1: its place in cards[]      */
    UBYTE hwGamma;                      /* the board applies GAMMA= itself   */
};
extern struct PrismCard cards[MAX_CARDS];

/* The drawing lock. Drawing code takes it with LOCK(), which also takes the
 * software pointer out of the shown bitmap (pointer.c puts it back once a
 * tick has passed without drawing), so nothing draws over it, reads it or
 * moves it. PrismD's own per-tick paths use ObtainSemaphore directly. */
struct PBitMap;
extern struct PBitMap *swOn;           /* bitmap the software pointer is drawn into */
extern volatile ULONG prismActivity;
void sw_hide(void);
/* drawing reached the pointer: take it out, and keep it out until a tick
 * passes in which nothing hits it again (pointer.c) */
void sw_hit(void);
UBYTE pen_nearest(const ULONG *rgbTab, ULONG rgb);   /* render.c */
/* Drawing into `p` (bitmap coordinates, inclusive): take the pointer out
 * if it is in the way; p == NULL: always. Caller holds the lock or Forbid. */
void sw_clear(struct PBitMap *p, WORD x0, WORD y0, WORD x1, WORD y1);
/* Bumped whenever pixels may change (every drawing lock, a client's
 * UnlockBitMap): a shadow board's tick compares and uploads the shown
 * bitmap only then (bitmap.c pbm_flush_shown), not 50 times a second. */
extern volatile ULONG pixelGen;
#define LOCK() do { ObtainSemaphore(&lock); prismActivity++; pixelGen++; \
                    if (swOn) sw_hit(); } while (0)
/* The lock for work that touches no pixels (palette tables, queries): the
 * software pointer stays where it is. */
#define LOCK_QUIET() ObtainSemaphore(&lock)
/* The lock for work on one known bitmap: the pointer leaves only if that is
 * the bitmap it is drawn into (a game locking its back buffer every frame
 * must not keep it away). */
#define LOCK_FOR(p) do { ObtainSemaphore(&lock); pixelGen++; \
                         if (mirSrc && (p) == mirSrc) mon2_mark(0, 0, 32767, 32767); \
                         if (swOn && (p) == swOn) { prismActivity++; sw_hide(); } } while (0)
extern volatile ULONG paletteGen;
void render_quit(void);
/* gels.c: Bobs (DrawGList) on Prism bitmaps */
void gels_init(void);
void gels_quit(void);
/* selftest.c: the board's text blit against a known answer (first mode set) */
void selftest_text(struct PrismCard *c);
/* is p one of the live Prism bitmaps? (a handle from a program; the
 * pointer is compared, never read) */
BOOL pbm_live(const struct PBitMap *p);
extern WORD swX, swY, swW, swH;        /* where it is drawn (pointer.c) */
/* Take the software pointer out if the rectangle touches it; p NULL means
 * "whatever is being drawn": always. The test is inline so the hot paths
 * (WritePixel, every clipped rectangle) make no call while the pointer
 * is elsewhere. */
/* SECONDMONITOR=MIRROR (prismd.c): the bitmap the second board copies, and
 * the rectangle drawn into it since the last copy. Every drawing path into
 * a Prism bitmap passes SW_CLEAR, and a program's own access LOCK_FOR, so
 * the copy needs no read-back of the first board's picture to find what
 * changed. */
extern struct PBitMap *mirSrc;
void mon2_mark(WORD x0, WORD y0, WORD x1, WORD y1);
#define SW_CLEAR(p, x0, y0, x1, y1) do { \
        if (mirSrc && (!(p) || (p) == mirSrc)) \
            mon2_mark((p) ? (x0) : 0, (p) ? (y0) : 0, (p) ? (x1) : 32767, (p) ? (y1) : 32767); \
        if (swOn && (!(p) || ((p) == swOn && (x1) >= swX && (x0) < swX + swW && \
                                 (y1) >= swY && (y0) < swY + swH))) \
            sw_clear((p), (x0), (y0), (x1), (y1)); } while (0)      /* bumped when a palette changes in place */
extern struct SignalSemaphore lock;     /* card registers, VRAM allocator,
                                           render buffers, bitmap table */
/* Drawing took the software pointer out (sw_hit): it goes back when the
 * outermost holder lets go of the lock, so it is gone only while something
 * draws under it, not until PrismD's next tick (pointer.c sw_back). Every
 * release of the lock goes through UNLOCK(). */
extern volatile UBYTE swBack;
void sw_back(void);
#define UNLOCK() do { if (swBack) sw_back(); ReleaseSemaphore(&lock); } while (0)

void dbg(const char *fmt, ...);
extern UBYTE dbgOn;                     /* prefs.log: the hot paths test this before calling dbg */

/* call trace for the debug log: each patched call's name, with the
 * RastPort's bitmap (TRACE=... build only: it is a lot of output) */
#ifdef PRISM_TRACE
void memchk(const char *where);
/* d0-d6 too: for the blits they are the positions, the size and the minterm */
#define TRACE(n) do { memchk(n); dbg("> " n " a0=%lx a1=%lx d0-6 %ld %ld %ld %ld %ld %ld %lx\n", \
    (ULONG)r->a[0], (ULONG)r->a[1], (LONG)(WORD)r->d[0], (LONG)(WORD)r->d[1], (LONG)(WORD)r->d[2], \
    (LONG)(WORD)r->d[3], (LONG)(WORD)r->d[4], (LONG)(WORD)r->d[5], (ULONG)r->d[6]); } while (0)
#else
#define TRACE(n)
#endif

/* VRAM of one card (prismd.c, bitmap.c; caller holds lock) */
LONG vram_alloc(struct PrismCard *c, ULONG size, UBYTE format, ULONG pitch, UWORD width, UWORD height);
struct PBitMap;
LONG vram_get_size(struct PrismCard *c, ULONG size, UBYTE format, ULONG pitch, UWORD width,
                   UWORD height, struct PBitMap *keep);   /* evicts its hidden bitmaps to fast RAM */
void vram_free(struct PrismCard *c, ULONG off);
ULONG vram_free_bytes(struct PrismCard *c, ULONG *largest);

/* ---- chunky bitmaps -------------------------------------------------
 *
 * A Prism bitmap is an ordinary struct BitMap, so code that knows nothing
 * about Prism can't crash on it: every Planes[] pointer aims at one
 * harmless chip-RAM "dummy" plane, shared by all (planar rendering we didn't
 * intercept lands there, invisibly). Flags bit 7 marks it and pad carries its index
 * in Prism's table; both survive the struct being copied (Intuition keeps
 * its own copy in Screen->BitMap). The real pixels are 8-bit chunky, in
 * VRAM (screens) or fast RAM (off-screen friends).
 */
#define BMF_PRISM       0x80
#define PBM_PAD_MAGIC   0xA000
#define PBM_MAX         1024

struct PBitMap {
    struct BitMap *bm;          /* the BitMap handed out                 */
    UBYTE         *pix;         /* chunky pixels                         */
    ULONG          bpr;         /* bytes per row of pix                  */
    UWORD          w, h;
    UBYTE          depth;       /* pens the owner may use (<= 8)         */
    UBYTE          bpp;         /* bytes per pixel: 1 = pens, 2/3/4 = RGB */
    UWORD         *penTab;      /* 16-bit: pen -> pixel (screen palette);
                                   24/32-bit pens go through rgbTab   */
    ULONG         *rgbTab;      /* pen -> 0x00RRGGBB (screen palette)    */
    UBYTE          fmt;         /* enum PrismFormat of the pixels        */
    UBYTE          inVram;
    ULONG          vramOff;
    struct BitMap *dummy;       /* shared 1-plane chip bitmap, Planes[]  */
    APTR           mem;         /* fast RAM block (off-screen bitmaps)   */
    UBYTE         *uploaded;    /* last successful device upload, shadows only */
    BOOL           uploadValid;
    UWORD          index;
    UWORD          locks;       /* cgx LockBitMap: pixels must not move  */
    UBYTE          direct;      /* Planes[0] = pix (pixel-format bitmaps) */
    APTR           owner;       /* struct PScreen whose display buffer
                                   this is (screen + screen buffers)     */
    ULONG          lastShown;   /* LRU stamp for VRAM eviction           */
    ULONG          modified;    /* prismActivity when last drawn into (the
                                   compositor composes what changed)     */
    UBYTE          blitFits;    /* the whole bitmap is within the board's
                                   direct blit limits (pbm_fits), so any
                                   rectangle in it is too               */
    struct PrismCard  *card;    /* the board it belongs to: its VRAM, the
                                   display it is shown on               */
    struct PrismBoard *bd;      /* card->b, kept here for the fast paths */
};

/* The Prism bitmap behind a BitMap, or NULL (bitmap.c keeps the table).
 * Inline: two to four of these per drawing call. */
extern struct PBitMap *pbmTable[PBM_MAX];
/* pbm_get and pbm_expand always inlined (as before 2026-10-15): render.c's
 * growth pushed GCC past its inlining budget, and they went out of line
 * on the hot paths (f_WritePixel, ScrollRaster, Text) */
static inline __attribute__((always_inline)) struct PBitMap *pbm_get(const struct BitMap *bm)
{
    struct PBitMap *p;
    UWORD i;

    if (!bm || !(bm->Flags & BMF_PRISM) || (bm->pad & 0xf000) != PBM_PAD_MAGIC)
        return NULL;
    i = bm->pad & 0x0fff;
    /* (no dummy yet: pbm_new still building it in this slot, and a stale
     * copy of an earlier bitmap's struct carries the slot number) */
    if (i >= PBM_MAX || !(p = pbmTable[i]) || !p->dummy)
        return NULL;
    /* a copy of the struct still points at its dummy plane - or, for
     * a bitmap made in a pixel format (see h_AllocBitMap), at its pixels */
    return (p->dummy->Planes[0] == bm->Planes[0] || (p->direct && bm->Planes[0] == p->pix))
           ? p : NULL;
}
/* prismd.c: the displayable bitmap of a screen Intuition is opening on a
 * Prism mode, PBM_REFUSED (the allocation must fail), or NULL (not ours) */
struct PBitMap *screen_bitmap_hook(ULONG w, ULONG h, ULONG depth, ULONG flags);
#define PBM_REFUSED     ((struct PBitMap *)-1)
struct PBitMap *pbm_new(struct PrismCard *c, UWORD w, UWORD h, UBYTE depth, UBYTE format,
                        UWORD *penTab, BOOL vram, BOOL clear);
void            pbm_free(struct PBitMap *p);
ULONG           pbm_count(void);
/* VRAM paging (bitmap.c, caller holds lock): move pixels in or out of
 * VRAM. Into VRAM evicts least recently shown bitmaps that aren't on
 * display or locked. */
BOOL            pbm_to_vram(struct PBitMap *p);
BOOL            pbm_to_fast(struct PBitMap *p);
BOOL            pbm_to_vram0(struct PBitMap *f);   /* f to VRAM offset 0 (a split's front) */
void pbm_surface(const struct PBitMap *, struct PrismSurface *);
BOOL pbm_upload(struct PBitMap *);
/* rows y .. y+h-1 only (the rest stays for the tick); the whole bitmap when
 * its upload history isn't valid */
BOOL pbm_upload_rows(struct PBitMap *, LONG y, LONG h);
BOOL pbm_prepare_mode(struct PrismCard *c);
void pbm_flush_shown(void);
enum PrismResult pbm_hw_fill(struct PBitMap *, UBYTE, UWORD, UWORD, UWORD, UWORD, ULONG);
enum PrismResult pbm_hw_copy(struct PBitMap *, struct PBitMap *, UWORD, UWORD, UWORD, UWORD, UWORD, UWORD);
BOOL pbm_invert(struct PBitMap *p, WORD x, WORD y, WORD w, WORD h);
enum PrismResult pbm_hw_rop(struct PBitMap *, struct PBitMap *, UWORD, UWORD, UWORD, UWORD, UWORD, UWORD, UBYTE);
enum PrismResult pbm_hw_expand(struct PBitMap *, UWORD, UWORD, UWORD, UWORD, const UBYTE *, ULONG, ULONG, ULONG, BOOL);
enum PrismResult pbm_hw_line(struct PBitMap *, WORD, WORD, WORD, WORD, ULONG);
enum PrismResult pbm_hw_ellipse(struct PBitMap *, WORD, WORD, WORD, WORD, WORD, WORD, WORD, WORD, ULONG);
enum PrismResult pbm_hw_copy_rows(struct PBitMap *, UWORD, UWORD, UWORD, UWORD, UWORD);
enum PrismResult pbm_hw_pattern(struct PBitMap *, UWORD, UWORD, UWORD, UWORD, const UWORD *, UWORD, UWORD, UWORD,
                                ULONG, ULONG, BOOL);
enum PrismResult pbm_hw_blend(struct PBitMap *, struct PBitMap *, UWORD, UWORD, UWORD, UWORD, UWORD, UWORD,
                              ULONG, UBYTE);
enum PrismResult pbm_hw_planar(const struct PrismPlanar *, struct PBitMap *, UWORD, UWORD, UWORD, UWORD, UWORD, UWORD, UBYTE, UBYTE);
enum PrismResult pbm_hw_planar_mask(const struct PrismPlanar *, struct PBitMap *, UWORD, UWORD, UWORD, UWORD, UWORD, UWORD,
                                    UBYTE, const UBYTE *, ULONG);

/* Fast paths for the common case, one of our own VRAM bitmaps on a linear
 * board: fills and copies the board's direct hooks can encode go straight
 * to them, inline in the caller, as before the surface layer - on a 68030
 * every extra call level (registers saved, arguments copied, a surface
 * built) costs a noticeable part of a small blit. A PBitMap already
 * guarantees what board_rect() checks besides the rectangle. A driver that
 * finds its blitter wedged sets PBF_ACCEL_BROKEN, which comes back as
 * PR_FAILED so the caller redraws on the CPU. Anything else goes through
 * pbm_hw_fill / pbm_hw_copy and the surface operations. */
/* Can a board do this operation at all (render.c's first choice)? The
 * board of a bitmap p: BOARD_CAN(p->bd, fill). */
/* the board has operation op: a table, one big enough to hold it (an older
 * driver's is shorter), and the operation in it */
#define BOARD_CAN(b, op) ((b)->ops && offsetof(struct PrismOps, op) < (b)->opsSize && (b)->ops->op)

#define HW_OK(p) ((p)->inVram && \
    !((p)->bd->flags & (PBF_SHADOW | PBF_ACCEL_BROKEN | PBF_SOFTWARE | PBF_PRESENT)))

static inline BOOL hw_fits(const struct PrismBoard *b, ULONG bytes, UWORD h, ULONG pitch)
{
    return (!b->blitMaxBytes || bytes <= b->blitMaxBytes) &&
        (!b->blitMaxRows || h <= b->blitMaxRows) &&
        (!b->blitMaxPitch || pitch <= b->blitMaxPitch);
}

/* Checking the limits for every blit cost 1.5-2.5% of a small fill or copy
 * on the 68030; a bitmap that fits as a whole is checked once, when it is
 * made (the board's limits are set before the first bitmap). */
static inline void pbm_fits(struct PBitMap *p)
{
    p->blitFits = hw_fits(p->bd, (ULONG)p->w * p->bpp, p->h, p->bpr);
}
#define FITS(p, bytes, h) ((p)->blitFits || hw_fits((p)->bd, bytes, h, (p)->bpr))

static inline enum PrismResult hw_direct(const struct PrismBoard *b)
{
    if (!(b->flags & PBF_ACCEL_BROKEN))
        return PR_DONE;
    dbg("driver: operation failed; acceleration disabled\n");
    return PR_FAILED;
}

/* The callers (render.c, p96.c) pass rectangles already clipped to the
 * bitmap, and copies only between bitmaps of one format; the general
 * path behind these still checks everything. */
static inline enum PrismResult pbm_fill(struct PBitMap *p, UBYTE bpp, UWORD x, UWORD y,
                                        UWORD w, UWORD h, ULONG c)
{
    struct PrismBoard *b = p->bd;
    if (HW_OK(p) && b->fillRect && (bpp == p->bpp || bpp == 1) &&
        FITS(p, (UWORD)w * (UWORD)bpp, h)) {
        b->fillRect(b, p->vramOff, p->bpr, bpp, x, y, w, h, c);
        return hw_direct(b);
    }
    return pbm_hw_fill(p, bpp, x, y, w, h, c);
}

static inline enum PrismResult pbm_copy(struct PBitMap *s, struct PBitMap *d, UWORD sx, UWORD sy,
                                        UWORD dx, UWORD dy, UWORD w, UWORD h)
{
    struct PrismBoard *b = s->bd;
    /* bitmaps on two boards: the general path (the CPU) */
    if (HW_OK(s) && d->inVram && d->bd == b &&
        ((s->blitFits && d->blitFits) ||
         (hw_fits(b, (UWORD)w * (UWORD)s->bpp, h, s->bpr) &&
          (!b->blitMaxPitch || d->bpr <= b->blitMaxPitch)))) {
        if (s == d && b->copyRect) {
            b->copyRect(b, s->vramOff, s->bpr, s->bpp, sx, sy, dx, dy, w, h);
            return hw_direct(b);
        }
        /* two of our bitmaps never share VRAM */
        if (s != d && b->copyBetween) {
            b->copyBetween(b, s->vramOff + (ULONG)sy * s->bpr + (ULONG)sx * s->bpp, s->bpr,
                           d->vramOff + (ULONG)dy * d->bpr + (ULONG)dx * d->bpp, d->bpr,
                           (UWORD)(w * d->bpp), h);
            return hw_direct(b);
        }
    }
    return pbm_hw_copy(s, d, sx, sy, dx, dy, w, h);
}

/* Lines: the driver's direct drawLine hook (the ZZ9000's), as 1.0 called
 * it - through the surface layer a 390-pixel line took a third longer on
 * the A4000. Everything else goes through the operation table. */
static inline enum PrismResult pbm_line(struct PBitMap *p, WORD x, WORD y, WORD dx, WORD dy, ULONG c)
{
    struct PrismBoard *b = p->bd;
    if (HW_OK(p) && b->drawLine && (p->blitFits || !b->blitMaxPitch || p->bpr <= b->blitMaxPitch)) {
        b->drawLine(b, p->vramOff, p->bpr, p->bpp, x, y, dx, dy, c);
        return hw_direct(b);
    }
    return pbm_hw_line(p, x, y, dx, dy, c);
}

/* Text: a timeout while the CPU feeds the template only turns blitter text
 * off (the driver counts it in faults and stops expanding), so it comes
 * back as PR_RETRY and this string is drawn on the CPU. */
static inline __attribute__((always_inline)) enum PrismResult pbm_expand(struct PBitMap *p, UWORD x, UWORD y, UWORD w, UWORD h,
                                          const UBYTE *src, ULONG mod, ULONG fg, ULONG bg, BOOL tr)
{
    struct PrismBoard *b = p->bd;
    if (p->card->textBad & (1 << p->bpp))
        return PR_DECLINED;                  /* failed its self-test: CPU text */
    if (HW_OK(p) && b->expandRect && FITS(p, (UWORD)w * (UWORD)p->bpp, h)) {
        ULONG f = b->faults;
        BOOL done = b->expandRect(b, p->vramOff, p->bpr, p->bpp, x, y, w, h,
                                  src, mod, fg, bg, tr);
        if (b->faults != f)
            return PR_RETRY;
        return done ? PR_DONE : PR_DECLINED;
    }
    return pbm_hw_expand(p, x, y, w, h, src, mod, fg, bg, tr);
}
/* prismd.c: is it the bitmap the card shows; a bitmap is going away */
BOOL            pbm_is_shown(struct PBitMap *p);
void            pbm_gone(struct PBitMap *p);
/* render.c: how graphics.library steps a mask's rows (before the patches) */
void mask_probe(void);
/* render.c: paint a whole bitmap one pen (caller holds lock) */
void            pbm_fill_pen(struct PBitMap *p, UBYTE pen);

#define LOW_SIZE 8192            /* stubs.S has it too */
ULONG *low_new(void);

/* ---- patch trampolines (stubs.S) -------------------------------------
 *
 * Every M2 patch is an assembly stub that saves d0-d7/a0-a6 and calls
 * h_<name>(struct Regs *). A handler that returns 0 passes the call on to
 * the original function with all registers untouched; one that returns 1
 * has handled it, and r->d[0] is the result.
 */
struct Regs {
    LONG d[8];
    LONG a[7];
};

#define RW(n) ((WORD)r->d[n])               /* WORD argument in dn       */

/* ---- area.c -------------------------------------------------------- */
BOOL area_check(const WORD *v, const UBYTE *f, WORD n, WORD *box);
void area_mask(UBYTE *buf, WORD bpr, WORD rows, const WORD *v, const UBYTE *f, WORD n,
               WORD ox, WORD oy, BOOL clearOutline);

/* ---- pointer.c ------------------------------------------------------ */
struct ViewPort;
void pointer_on(struct ViewPort *vp, struct PrismCard *c);   /* lock held */
extern volatile UBYTE pointerPending;        /* a move waits for the lock  */
void pointer_catchup(void);                  /* lock NOT held: apply it    */
void pointer_off(void);                      /* lock held                 */
void pointer_bar(BOOL none);                 /* lock held: no pointer on this screen */
void pointer_colours(struct ViewPort *vp);   /* lock held                 */
void pointer_compose(struct PBitMap *, WORD);
void present_tick(void);
BOOL present_ready(struct PrismCard *c);
BOOL present_split(struct PrismCard *c);        /* a drag shown by the card's bands or split */
BOOL present_active(void);                      /* anything composed or split now */
BOOL prism_dragging(void);
BOOL prism_hw_overlay(void);             /* HWOVERLAY= (prefs): layers on the board's overlay */
BOOL prism_any_shadow(void);           /* a board with PBF_SHADOW is driven */
/* an oversized (autoscroll) screen on the card: how far it is scrolled */
BOOL prism_display_scroll(struct PrismCard *c, WORD *rx, WORD *ry);
/* scroll it so the pointer (screen coordinates) stays in view; lock held */
BOOL prism_autoscroll(struct PrismCard *c, WORD mx, WORD my);
/* a span screen in front (SECONDMONITOR=SPAN): the board screen x is on and
 * where its half starts (*ox); NULL otherwise. Lock held. */
struct PrismCard *prism_span_card(WORD x, WORD *ox);
/* where board c's half of the span screen in front starts, or -1 */
WORD prism_span_origin(const struct PrismCard *c);
BOOL prism_software_pointer(void);
void present_stop(struct PrismCard *c);
void present_invalidate(struct PrismCard *c);   /* compose card c's frame afresh */
struct Screen;
BOOL present_reserve(struct Screen *);
struct PBitMap *prism_display_bitmap(struct PrismCard *c);   /* what card c shows */
UBYTE prism_ncards(void);                    /* boards PrismD drives (1 or 2) */
/* for arexx.c (prismd.c): board k's name, VRAM bytes (and free), PBF_* flags; the
 * Test picture on board k (PRISM_TEST_*) and its end; dark now or awake now
 * (POWERSAVE's two states); 'P' POWERSAVE minutes, 'L' the log level */
const char *prism_board_name(UBYTE k);
ULONG prism_board_vram(UBYTE k, ULONG *freeBytes);
ULONG prism_board_flags(UBYTE k);
LONG  prism_test(UBYTE k, ULONG w, ULONG h, ULONG bits, ULONG hz);
void  prism_test_stop(void);
void  prism_sleep(BOOL on);
BOOL  prism_is_dark(void);
/* for cgx.c: a program sets the monitor of the board vp's screen is on to a
 * setPower level (0 on) */
void  prism_dpms(struct ViewPort *vp, UBYTE level);
UBYTE *prism_setting(char which);
/* arexx.c: PrismD's ARexx port "PRISM" (docs/arexx.md) */
BOOL  arexx_init(void);
void  arexx_tick(void);                      /* the main loop, every tick */
void  arexx_quit(void);
struct Screen *prism_display_layers(struct PrismCard *,struct PBitMap **,struct PBitMap **,WORD *,WORD *,UWORD *,UWORD *);
struct PBitMap *prism_screen_bitmap(struct PrismCard *c, struct Screen *s); /* what s shows on c, NULL: native */
void prism_board_colours(struct PrismCard *c, const ULONG *tab, ULONG *out); /* a palette as c shows it */
struct Screen *prism_back_screen(struct PrismCard *c, struct Screen *s);  /* what a drag of s uncovers on c */
BOOL p96_pip_active(struct Screen *);
/* the screen's PIPs into the frame; frame rows skipY0..skipY1-1 are left alone */
void p96_pip_compose(struct PBitMap *,struct Screen *,WORD,WORD skipY0,WORD skipY1);
/* the frame rows (screenTop added) any PIP of the screen covers; FALSE = none */
BOOL p96_pip_rows(struct Screen *,WORD screenTop,WORD *y0,WORD *y1);
/* a PIP source a program can write into without a call PrismD sees */
BOOL p96_pip_volatile(struct Screen *);
extern ULONG pipGen;                    /* bumped when a PIP opens, closes or changes */
/* cgxvideo.library's video layers ride on the PIPs (p96.c) */
struct Window;
APTR p96_pip_attach(struct Window *w, struct PBitMap *source, UWORD sw, UWORD sh, LONG left, LONG top, LONG right, LONG bottom, LONG keyPen);
/* once a frame: layers on a board's overlay follow their windows. TRUE: on the
 * boards with setBands, before present_tick; FALSE: on the others, after it */
void p96_pip_hw_tick(BOOL bands);
void p96_pip_window_gone(struct Window *w);   /* CloseWindow: its PIPs leave the list */
BOOL prism_screen_autoscroll(struct Screen *s);
void p96_pip_indent(APTR pip, LONG left, LONG top, LONG right, LONG bottom);
void p96_pip_detach(APTR pip);

/* ---- cgxvideo.c: Prism's own cgxvideo.library (video layers) ------- */
BOOL cgxvideo_init(void);
BOOL cgxvideo_remove(void);
/* the frame rows pointer_compose would draw on; FALSE = it draws nothing */
BOOL pointer_compose_rows(struct PrismCard *c,WORD top,WORD *y0,WORD *y1);
BOOL pointer_is_card(const struct PrismCard *c);
extern volatile WORD posX, posY;        /* the pointer's position (pointer.c) */
extern struct Screen *volatile ptrMirror;   /* a mirrored chipset screen (pointer.c) */
extern UBYTE ptrMirrorScale;
void pointer_tick(void);                     /* PrismD main loop          */


/* ---- render.c, for cgx.c -------------------------------------------- */
typedef void (*rect_cb)(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                        WORD ox, WORD oy, void *ctx);
/* quick = a short operation: may run under Forbid() instead of taking
 * the semaphores (render.c draw_lock) */
void clip_rp_q(struct RastPort *rp, WORD x0, WORD y0, WORD x1, WORD y1,
               rect_cb cb, void *ctx, BOOL quick);
void clip_rp(struct RastPort *rp, WORD x0, WORD y0, WORD x1, WORD y1, rect_cb cb, void *ctx);
/* 4096 longs of row space, render.c's. The cgx.c and p96.c callbacks
 * borrow it: every rect_cb runs with `lock` held, so only one at a time
 * (two private 16 KB copies were a tenth of PrismD's memory). */
extern ULONG rgbRow[4096 + 8];
#define PRISM_ROWBUF ((UBYTE *)rgbRow)
/* cgx.c: a row of RGB bytes into a 15 to 32-bit format */
BOOL row_from_rgb(UBYTE fmt, const UBYTE *s, UBYTE sb, UBYTE ro, UBYTE go, UBYTE bo, UBYTE *d, WORD n);
/* ... and a row of any bitmap into RGB bytes, db a pixel (a fourth is 0) */
void row_to_rgb(struct PBitMap *p, const UBYTE *row, UBYTE db, UBYTE ro, UBYTE go, UBYTE bo, UBYTE *d, WORD n);

/* 16-bit pixel for an 8-bit R,G,B, as the 68k stores it. */
static inline UWORD rgb16(UBYTE fmt, UBYTE r, UBYTE g, UBYTE b)
{
    UWORD v;
    if (fmt == PF_BGR565LE || fmt == PF_BGR555LE) { UBYTE t = r; r = b; b = t; }
    if (fmt == PF_RGB555LE || fmt == PF_RGB555BE || fmt == PF_BGR555LE)
        v = ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3);
    else
        v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
    return (fmt == PF_RGB565LE || fmt == PF_RGB555LE || fmt == PF_BGR565LE ||
            fmt == PF_BGR555LE) ? (UWORD)((v << 8) | (v >> 8)) : v;
}

/* ...and back to 0x00RRGGBB */
static inline ULONG rgb32(UBYTE fmt, UWORD v)
{
    ULONG r, g, b;
    if (fmt == PF_RGB565LE || fmt == PF_RGB555LE || fmt == PF_BGR565LE || fmt == PF_BGR555LE)
        v = (v << 8) | (v >> 8);
    if (fmt == PF_RGB555LE || fmt == PF_RGB555BE || fmt == PF_BGR555LE) {
        r = (v >> 10) & 31; g = (v >> 5) & 31; b = v & 31;
        r = (r << 3) | (r >> 2); g = (g << 3) | (g >> 2); b = (b << 3) | (b >> 2);
    } else {
        r = (v >> 11) & 31; g = (v >> 5) & 63; b = v & 31;
        r = (r << 3) | (r >> 2); g = (g << 2) | (g >> 4); b = (b << 3) | (b >> 2);
    }
    if (fmt == PF_BGR565LE || fmt == PF_BGR555LE)
        return (b << 16) | (g << 8) | r;
    return (r << 16) | (g << 8) | b;
}

/* ---- cgx.c ---------------------------------------------------------- */
BOOL cgx_init(void);
BOOL cgx_remove(void);              /* FALSE while programs have it open */

/* ---- p96.c: Prism's own Picasso96API.library ---------------------- */
BOOL p96_init(void);
BOOL p96_remove(void);

/* ---- prismd.c: the mode table, for cgx.c ----------------------------- */
struct PrismModeInfo {
    ULONG       id;
    UWORD       w, h;
    UBYTE       fmt, bpp;
    const char *name;
};
ULONG prism_mode_count(void);
BOOL  prism_mode(ULONG index, struct PrismModeInfo *mi);
BOOL  prism_mode_by_id(ULONG id, struct PrismModeInfo *mi);

/* ---- pixel formats -------------------------------------------------- */

static inline UBYTE pf_bpp(UBYTE fmt)
{
    switch (fmt) {
    case PF_CLUT8:  return 1;
    case PF_RGB24: case PF_BGR24: return 3;
    case PF_ARGB32: case PF_BGRA32: case PF_RGBA32: return 4;
    }
    return 2;
}

/* one pixel of a direct-colour format to 0x00RRGGBB */
static inline ULONG pf_get(UBYTE fmt, const UBYTE *s)
{
    switch (fmt) {
    case PF_RGB24:  return ((ULONG)s[0] << 16) | ((ULONG)s[1] << 8) | s[2];
    case PF_BGR24:  return ((ULONG)s[2] << 16) | ((ULONG)s[1] << 8) | s[0];
    case PF_ARGB32: return ((ULONG)s[1] << 16) | ((ULONG)s[2] << 8) | s[3];
    case PF_BGRA32: return ((ULONG)s[2] << 16) | ((ULONG)s[1] << 8) | s[0];
    case PF_RGBA32: return ((ULONG)s[0] << 16) | ((ULONG)s[1] << 8) | s[2];
    }
    return rgb32(fmt, *(const UWORD *)s);
}

/* always inlined: called out of line, GCC gave its callers (line_cb,
 * f_WritePixel) a frame pointer - a register fewer in their loops, lines
 * 15% slower on the 68030 (2026-10-15) */
static inline __attribute__((always_inline)) void pf_put(UBYTE fmt, ULONG c, UBYTE *d)
{
    UBYTE r = c >> 16, g = c >> 8, b = c;
    switch (fmt) {
    case PF_RGB24:  d[0] = r; d[1] = g; d[2] = b; return;
    case PF_BGR24:  d[0] = b; d[1] = g; d[2] = r; return;
    case PF_ARGB32: d[0] = 0; d[1] = r; d[2] = g; d[3] = b; return;
    case PF_BGRA32: d[0] = b; d[1] = g; d[2] = r; d[3] = 0; return;
    case PF_RGBA32: d[0] = r; d[1] = g; d[2] = b; d[3] = 0; return;
    }
    *(UWORD *)d = rgb16(fmt, r, g, b);
}

/* CyberGraphX PIXFMT_* <-> Prism formats (PF_COUNT = not supported) */
static inline UBYTE pf_from_pixfmt(ULONG pf)
{
    static const UBYTE map[14] = {
        PF_CLUT8, PF_RGB555BE, PF_COUNT, PF_RGB555LE, PF_BGR555LE, PF_RGB565BE, PF_COUNT,
        PF_RGB565LE, PF_BGR565LE, PF_RGB24, PF_BGR24, PF_ARGB32, PF_BGRA32, PF_RGBA32
    };
    return pf < 14 ? map[pf] : PF_COUNT;
}

static inline ULONG pf_to_pixfmt(UBYTE fmt)
{
    switch (fmt) {
    case PF_RGB555BE: return 1;  case PF_RGB555LE: return 3;
    case PF_RGB565BE: return 5;  case PF_RGB565LE: return 7;
    case PF_BGR555LE: return 4;  case PF_BGR565LE: return 8;
    case PF_RGB24:    return 9;  case PF_BGR24:    return 10;
    case PF_ARGB32:   return 11; case PF_BGRA32:   return 12;
    case PF_RGBA32:   return 13;
    }
    return 0;
}

#endif /* PRISMINT_H */
