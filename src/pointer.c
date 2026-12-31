/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones
 * Copyright (C) 2026 Stefan Reinauer */
/*
 * pointer.c - the mouse pointer on the card.
 *
 * Intuition shows its pointer with sprite 0: ChangeSprite/ChangeExtSpriteA
 * give the image, MoveSprite the position. The patches let the original
 * run (the native display keeps its pointer) and keep a copy here; while a
 * Prism screen is in front the board's hardware cursor shows it - or, on a
 * board without a working one (or SOFTWAREPOINTER=ON), a software sprite
 * drawn into the shown bitmap with what was under it saved (sw_*), and
 * while the compositor runs (dragging, PIPs), pointer_compose.
 *
 * Position updates come from input.device's task, so they only touch the
 * board when Prism's lock is free right then; otherwise PrismD's main loop
 * applies the latest one on its next tick.
 */
#include <exec/types.h>
#include <graphics/sprite.h>
#include <graphics/view.h>
#include <intuition/intuitionbase.h>
#include <exec/memory.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <string.h>
#include "prism.h"
#include "prismint.h"
#include "composite.h"

extern struct IntuitionBase *IntuitionBase;
LONG call_regs(APTR fn, struct Regs *r);
extern APTR o_MoveSprite, o_ChangeSprite, o_ChangeExtSpriteA;

static UBYTE image[CURSOR_SIZE * CURSOR_SIZE];   /* unshifted, pens 0..3   */
static UBYTE shifted[CURSOR_SIZE * CURSOR_SIZE];
static UBYTE colours[9];
static BOOL  haveImage, on;
static BOOL  barred;             /* the screen in front asked for no pointer */
static volatile BOOL dirtyImage, dirtyPos;
volatile WORD posX, posY;     /* sprite position on the display (prismint.h) */
/* a mirrored chipset screen (MIRRORCHIPSET): the pointer follows that screen's
 * own mouse position, times the mirror's scale (prismd.c sets both) */
struct Screen *volatile ptrMirror;
UBYTE ptrMirrorScale = 1;
static WORD loadedDX = -1, loadedDY = -1;        /* clip shift now loaded  */
static struct ViewPort *vpOn;
static WORD  imgW, imgH;                         /* extent of the image    */
static WORD  imgScale = 1;                       /* 2: drawn double (Low Res) */

/* Software sprite: drawn into the shown bitmap, with what was under it. */
struct PBitMap *swOn;
/* the card showing the front screen (pointer_on): its cursor is the pointer */
static struct PrismCard *ptrCard = &cards[0];
#define PB (ptrCard->b)
static void shown_origin(WORD *ox, WORD *oy);
volatile ULONG prismActivity;
WORD swX, swY, swW, swH;                        /* drawn rectangle (prismint.h) */
static ULONG swSeen;
static volatile ULONG swHits;                    /* drawing that took it out */
volatile UBYTE swBack;                           /* ... and it waits for UNLOCK */
static BOOL  swDirty;
static UBYTE *swSave;                   /* allocated at the first draw */

/* The resolution a pointer asks for (SPRITERESN_140NS: lores, "Low Res" in
 * Pointer preferences; _70NS: hires), 0 when it asks for none. Intuition
 * puts it into the ColorMap before it changes the sprite, for modes with
 * DIPF_IS_SPRITES_CHNG_RES. */
static UBYTE pointer_resolution(struct ViewPort *vp)
{
    struct ColorMap *cm = vp ? vp->ColorMap : NULL;
    UBYTE res;
    if (!cm || cm->Type < COLORMAP_TYPE_V39 || !IS_PRISM_ID(GetVPModeID(vp)))
        return 0;
    res = cm->SpriteResolution;
    if (res == (UBYTE)SPRITERESN_DEFAULT)
        res = cm->SpriteResDefault;
    return res;
}

/* Decode Amiga sprite data: control words, then per line ww words of
 * plane 0 and ww words of plane 1 (ww = 1, 2 or 4 for 16/32/64 wide);
 * twice: every pixel two wide and two high, if that fits. */
static void decode(const UWORD *posctl, UWORD height, UWORD ww, BOOL twice)
{
    const UWORD *d = posctl + 2 * ww;
    UWORD y, x, w;

    if (!posctl || !height)
        return;
    if (ww < 1) ww = 1;
    if (ww > 4) ww = 4;
    if (height > CURSOR_SIZE) height = CURSOR_SIZE;
    memset(image, 0, sizeof(image));
    for (y = 0; y < height; y++, d += 2 * ww)
        for (w = 0; w < ww; w++)
            for (x = 0; x < 16; x++) {
                UBYTE v = ((d[w] >> (15 - x)) & 1) | (((d[ww + w] >> (15 - x)) & 1) << 1);
                image[y * CURSOR_SIZE + w * 16 + x] = v;
            }
    /* the part of the 64x64 box the image uses: all the save-under needs */
    imgW = imgH = 0;
    for (y = 0; y < CURSOR_SIZE; y++)
        for (x = 0; x < CURSOR_SIZE; x++)
            if (image[y * CURSOR_SIZE + x]) {
                if (x >= imgW) imgW = x + 1;
                if (y >= imgH) imgH = y + 1;
            }
    imgScale = 1;
    if (twice && imgW <= CURSOR_SIZE / 2 && imgH <= CURSOR_SIZE / 2) {
        /* in place, from the last pixel back */
        WORD i, j;
        for (j = 2 * imgH - 1; j >= 0; j--)
            for (i = 2 * imgW - 1; i >= 0; i--)
                image[j * CURSOR_SIZE + i] = image[(j >> 1) * CURSOR_SIZE + (i >> 1)];
        imgW *= 2;
        imgH *= 2;
        imgScale = 2;
    }
    haveImage = TRUE;
    dirtyImage = TRUE;
    swDirty = TRUE;
}

/* Sprite colours 17-19 of the screen on the card. */
static void load_colours(struct ViewPort *vp)
{
    ULONG t[9];
    UBYTE i;
    if (!vp || !vp->ColorMap)
        return;
    GetRGB32(vp->ColorMap, 17, 3, t);
    for (i = 0; i < 9; i++)
        colours[i] = t[i] >> 24;
}

/* does the image fit the board's sprite? (a 64x64 pointer on a ZZ9000,
 * whose sprite is 32x48, is drawn by the software pointer instead) */
static BOOL image_fits(void)
{
    return (!PB->cursorW || imgW <= PB->cursorW) && (!PB->cursorH || imgH <= PB->cursorH);
}

static BOOL pointer_software(void)
{
    /* the card's cursor during a drag too: drawn into the composed frame,
     * the pointer cost 64 full rows read back and written per step */
    if (!on || barred) return FALSE;
    return prism_software_pointer() || !(PB->flags & PBF_HW_CURSOR) ||
        !PB->cursorImage || !PB->cursorShow || !PB->cursorMove || !image_fits();
}
/* The board's cursor, unless PrismPrefs asks for the software pointer, the
 * image is bigger than the sprite, or a composed frame (dragging, PIPs)
 * carries the pointer. */
static BOOL hardware_pointer(void)
{
    return !barred && (PB->flags & PBF_HW_CURSOR) && PB->cursorImage &&
        PB->cursorShow && PB->cursorMove && !prism_software_pointer() && image_fits() &&
        (!pointer_software() || !present_ready(ptrCard));
}

/* Take the software pointer out again (lock held). */
void sw_hide(void)
{
    struct PBitMap *p = swOn;
    WORD r;
    ULONG n;
    if (!p)
        return;
    swOn = NULL;
    pixelGen++;                          /* a shadow board uploads the restored pixels */
    if (p->bd->waitBlit)
        p->bd->waitBlit(p->bd);
    n = (ULONG)swW * p->bpp;
    for (r = 0; r < swH; r++)
        CopyMem(swSave + r * n, p->pix + (ULONG)(swY + r) * p->bpr + (ULONG)swX * p->bpp, n);
}

void sw_hit(void)
{
    swHits++;
    if (swOn)
        swBack = 1;
    sw_hide();
}

void sw_clear(struct PBitMap *p, WORD x0, WORD y0, WORD x1, WORD y1)
{
    if (!swOn)
        return;
    if (p && (p != swOn || x1 < swX || x0 >= swX + swW || y1 < swY || y0 >= swY + swH))
        return;
    prismActivity++;
    sw_hit();
}

/* Draw the software pointer into the shown bitmap at the sprite position,
 * keeping what was under it (lock held, not drawn now). */
static WORD swPX, swPY;                         /* position it was drawn for */

static void sw_draw(struct PBitMap *p)
{
    UBYTE pixels[4][4];
    WORD px, py, x0, y0, x1, y1, x, y;
    UBYTE pen, k, bpp = p->bpp;
    ULONG n;
    /* MoveSprite and the image decode run in input.device without the
     * lock: take the position once, and clear the flag first so a change
     * made meanwhile draws again on the next tick */
    swDirty = FALSE;
    {
        WORD ox, oy;
        shown_origin(&ox, &oy);              /* sw_draw: nothing is composed */
        px = posX - ox; py = posY - oy;
    }
    x0 = px; y0 = py; x1 = px + imgW; y1 = py + imgH;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (WORD)p->w) x1 = p->w;
    if (y1 > (WORD)p->h) y1 = p->h;
    if (x0 >= x1 || y0 >= y1)
        return;
    if (!swSave && !(swSave = AllocVec(CURSOR_SIZE * CURSOR_SIZE * 4, MEMF_PUBLIC)))
        return;                          /* no save-under, no pointer */
    for (pen = 1; pen < 4; pen++)
        composite_put(p, pixels[pen], ((ULONG)colours[(pen - 1) * 3] << 16) |
                      ((ULONG)colours[(pen - 1) * 3 + 1] << 8) | colours[(pen - 1) * 3 + 2]);
    if (p->bd->waitBlit)
        p->bd->waitBlit(p->bd);
    swX = x0; swY = y0; swW = x1 - x0; swH = y1 - y0;
    n = (ULONG)swW * bpp;
    for (y = y0; y < y1; y++) {
        UBYTE *row = p->pix + (ULONG)y * p->bpr + (ULONG)x0 * bpp;
        const UBYTE *img = image + (y - py) * CURSOR_SIZE + (x0 - px);
        CopyMem(row, swSave + (y - y0) * n, n);
        for (x = 0; x < swW; x++)
            if ((pen = img[x]))
                for (k = 0; k < bpp; k++)
                    row[x * bpp + k] = pixels[pen][k];
    }
    swOn = p;
    pixelGen++;                          /* a shadow board uploads the pointer */
    swPX = posX; swPY = posY;                 /* as read: sw_tick compares with posX/posY */
}

/* Move the software pointer already drawn in p (lock held). Taking it out
 * and drawing it again left the picture without a pointer for as long as
 * the drawing took - on a Zorro II card long enough for the display to
 * show it: the pointer flickered while it moved (LIV2, Picasso II in
 * Copperline, 2026-12-09). So the new place is drawn first, its
 * background taken from the picture except where the old pointer is
 * (that comes from the old save-under), and only then is the part of the
 * old place the new one does not cover put back. */
static UBYTE *swSave2;
static UBYTE swLine[CURSOR_SIZE * 4];

static void sw_move(struct PBitMap *p)
{
    UBYTE pixels[4][4];
    WORD px, py, x0, y0, x1, y1, x, y, i, ox0, oy0, ox1, oy1;
    UBYTE pen, k, bpp = p->bpp, *old, *nw;
    ULONG n, orow;
    if (!swSave2 && !(swSave2 = AllocVec(CURSOR_SIZE * CURSOR_SIZE * 4, MEMF_PUBLIC))) {
        sw_hide();
        sw_draw(p);
        return;
    }
    swDirty = FALSE;
    {
        WORD ox, oy;
        shown_origin(&ox, &oy);
        px = posX - ox; py = posY - oy;
    }
    x0 = px; y0 = py; x1 = px + imgW; y1 = py + imgH;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (WORD)p->w) x1 = p->w;
    if (y1 > (WORD)p->h) y1 = p->h;
    if (x0 >= x1 || y0 >= y1) {
        sw_hide();
        return;
    }
    for (pen = 1; pen < 4; pen++)
        composite_put(p, pixels[pen], ((ULONG)colours[(pen - 1) * 3] << 16) |
                      ((ULONG)colours[(pen - 1) * 3 + 1] << 8) | colours[(pen - 1) * 3 + 2]);
    if (p->bd->waitBlit)
        p->bd->waitBlit(p->bd);
    ox0 = swX; oy0 = swY; ox1 = swX + swW; oy1 = swY + swH;
    old = swSave; nw = swSave2;
    orow = (ULONG)swW * bpp;
    n = (ULONG)(x1 - x0) * bpp;
    /* the new place: save what is under it, draw the pointer over a copy.
     * Its rows go from the side away from the old place: the rows the old
     * pointer is not on come first, so while they are written the picture
     * holds the whole old pointer, and after that never less than the whole
     * new one (top down, a pointer moving down lost rows for a moment) */
    for (i = 0; i < y1 - y0; i++) {
        UBYTE *row;
        y = (y0 > oy0) ? y1 - 1 - i : y0 + i;
        row = p->pix + (ULONG)y * p->bpr + (ULONG)x0 * bpp;
        UBYTE *s = nw + (ULONG)(y - y0) * n;
        const UBYTE *img = image + (y - py) * CURSOR_SIZE + (x0 - px);
        CopyMem(row, s, n);
        if (y >= oy0 && y < oy1) {
            WORD a0 = x0 > ox0 ? x0 : ox0, a1 = x1 < ox1 ? x1 : ox1;
            if (a0 < a1)
                CopyMem(old + (ULONG)(y - oy0) * orow + (ULONG)(a0 - ox0) * bpp,
                        s + (ULONG)(a0 - x0) * bpp, (ULONG)(a1 - a0) * bpp);
        }
        CopyMem(s, swLine, n);
        for (x = 0; x < x1 - x0; x++)
            if ((pen = img[x]))
                for (k = 0; k < bpp; k++)
                    swLine[x * bpp + k] = pixels[pen][k];
        CopyMem(swLine, row, n);
    }
    /* the old place, where the new one does not cover it */
    for (y = oy0; y < oy1; y++) {
        const UBYTE *src = old + (ULONG)(y - oy0) * orow;
        UBYTE *dst = p->pix + (ULONG)y * p->bpr + (ULONG)ox0 * bpp;
        if (y < y0 || y >= y1 || ox1 <= x0 || ox0 >= x1)
            CopyMem((APTR)src, dst, orow);
        else {
            if (ox0 < x0)
                CopyMem((APTR)src, dst, (ULONG)(x0 - ox0) * bpp);
            if (ox1 > x1)
                CopyMem((APTR)(src + (ULONG)(x1 - ox0) * bpp), dst + (ULONG)(x1 - ox0) * bpp,
                        (ULONG)(ox1 - x1) * bpp);
        }
    }
    swSave = nw;
    swSave2 = old;
    swX = x0; swY = y0; swW = x1 - x0; swH = y1 - y0;
    swOn = p;
    pixelGen++;                          /* a shadow board uploads both places */
    swPX = posX; swPY = posY;
}

/* PrismD's tick: is the software sprite wanted, and where? (lock held) */
static void sw_tick(void)
{
    struct PBitMap *p = prism_display_bitmap(ptrCard);
    BOOL want = on && !barred && haveImage && !hardware_pointer() && !present_ready(ptrCard) &&
        p && !p->locks && !(p->bd->flags & PBF_PRESENT);
    if (!want) {
        sw_hide();
        return;
    }
    /* drawing that hit it took it out: it goes back on this tick, whatever
     * drew there. Waiting for a tick without a hit kept it away for as long
     * as anything under it kept drawing - a window opening, Workbench
     * filling a drawer, text under it (LIV2: gone "whenever the screen is
     * updating"). */
    swSeen = swHits;
    if (swOn && !swDirty && swOn == p && swPX == posX && swPY == posY)
        return;
    if (swOn == p)
        sw_move(p);                      /* no picture without the pointer */
    else {
        sw_hide();
        sw_draw(p);
    }
}

/* UNLOCK (prismint.h), or render.c's quick path under Forbid with the lock
 * free: drawing took the pointer out and is done - put it back now, unless
 * an outer holder of the lock is still in the middle of drawing (it would
 * draw over it unasked). */
void sw_back(void)
{
    if (lock.ss_NestCount > 1)
        return;
    swBack = 0;
    if (on && haveImage)
        sw_tick();
}

/* Where a composed frame shows the pointer: its display position, kept on
 * the frame. Below a dragged screen Intuition lets the pointer go as far
 * as the screen behind reaches; when that screen is bigger than the
 * frame the pointer would leave the picture (issue #1, beta 5). */
static void frame_pos(UWORD w, UWORD h, WORD *x, WORD *y)
{
    *x = posX; *y = posY;
    if (*x > (WORD)w - 1) *x = w - 1;
    if (*y > (WORD)h - 1) *y = h - 1;
}

BOOL pointer_compose_rows(struct PrismCard *c,WORD top,WORD *y0,WORD *y1)
{
    struct PBitMap *front,*back; WORD t,backTop,x; UWORD w=32767,h=32767;
    (void)top;
    /* only the board showing the front screen has the pointer */
    if (!haveImage || c != ptrCard || !pointer_software()) return FALSE;
    prism_display_layers(c,&front,&back,&t,&backTop,&w,&h);
    frame_pos(w,h,&x,y0);*y1=*y0+CURSOR_SIZE;
    return TRUE;
}

void pointer_compose(struct PBitMap *dst,WORD top)
{
    UBYTE pixels[4][4];
    WORD x,y,px,py;UBYTE pen,k;
    (void)top;
    if (!haveImage || dst->card != ptrCard || !pointer_software()) return;
    frame_pos(dst->w,dst->h,&px,&py);           /* position taken once (see sw_draw) */
    /* Quantize the three sprite colours once, rather than once per pixel. */
    for(pen=1;pen<4;pen++) {
        ULONG rgb=((ULONG)colours[(pen-1)*3]<<16)|
            ((ULONG)colours[(pen-1)*3+1]<<8)|colours[(pen-1)*3+2];
        composite_put(dst,pixels[pen],rgb);
    }
    for(y=0;y<CURSOR_SIZE;y++) for(x=0;x<CURSOR_SIZE;x++) {
        LONG dx=(LONG)px+x,dy=(LONG)py+y;
        UBYTE *d;
        pen=image[y*CURSOR_SIZE+x];
        if(!pen || dx<0 || dy<0 || dx>=dst->w || dy>=dst->h) continue;
        d=dst->pix+dy*dst->bpr+dx*dst->bpp;
        for(k=0;k<dst->bpp;k++)d[k]=pixels[pen][k];
    }
}
/* Where the shown screen's origin is on the display. With nothing composed
 * the board scans the front screen out from its own top left, whatever
 * its LeftEdge and TopEdge (a screen moved while dragging is off, or
 * before the compositor has its frame): the pointer, in display
 * coordinates, then goes at its place on that screen. Lock held. */
static void shown_origin(WORD *ox, WORD *oy)
{
    struct PBitMap *f, *b; WORD top, bt; UWORD w, h;
    struct Screen *s;
    WORD sx;
    *ox = *oy = 0;
    /* a span screen: this board's half of it (board 1 shows a copy) */
    if ((sx = prism_span_origin(ptrCard)) >= 0) {
        *ox = sx;
        return;
    }
    if ((s = prism_display_layers(ptrCard, &f, &b, &top, &bt, &w, &h))) {
        WORD rx, ry;
        *ox = s->LeftEdge;
        /* a composed frame with dragging on has the screen at its TopEdge
         * already; with dragging off (a PIP) it is composed at row 0 */
        if (!((present_ready(ptrCard) || present_split(ptrCard)) && prism_dragging()))
            *oy = s->TopEdge;
        /* an oversized screen: the display starts rx,ry into it */
        if (prism_display_scroll(ptrCard, &rx, &ry)) {
            *ox += rx;
            *oy += ry;
        }
    }
}

/* Push image (shifted for a negative position) and position. Caller holds
 * the lock and the cursor is on. */
static void apply(void)
{
    WORD x = posX, y = posY, dx = 0, dy = 0, ox, oy;
    if (!hardware_pointer()) {
        if (PB->cursorShow) PB->cursorShow(PB,FALSE);
        dirtyPos=FALSE;dirtyImage=TRUE;
        return;
    }
    shown_origin(&ox, &oy);
    x -= ox;
    y -= oy;

    if (x < 0) { dx = -x; x = 0; }
    if (y < 0) { dy = -y; y = 0; }
    if (dx >= CURSOR_SIZE) dx = CURSOR_SIZE - 1;
    if (dy >= CURSOR_SIZE) dy = CURSOR_SIZE - 1;
    if (dirtyImage || dx != loadedDX || dy != loadedDY) {
        WORD r;
        memset(shifted, 0, sizeof(shifted));
        for (r = dy; r < CURSOR_SIZE; r++)
            memcpy(shifted + (r - dy) * CURSOR_SIZE, image + r * CURSOR_SIZE + dx,
                   CURSOR_SIZE - dx);
        PB->cursorImage(PB, shifted, colours);
        loadedDX = dx;
        loadedDY = dy;
        dirtyImage = FALSE;
    }
    PB->cursorMove(PB, x, y);
    dirtyPos = FALSE;
}

/* The screen in front has a pointer, or was opened with P96SA_NoSprite and
 * has none, drawn by the board or by us. Positions are followed all the
 * same (an oversized screen scrolls by them). Before pointer_on; lock held. */
void pointer_bar(BOOL none)
{
    barred = none;
}

/* A Prism screen came to the front, on card c (lock held). */
void pointer_on(struct ViewPort *vp, struct PrismCard *c)
{
    /* the front screen is now on another board: the pointer leaves the
     * old one (its cursor off, a software sprite taken out) */
    if (c != ptrCard) {
        sw_hide();
        if (on && PB->cursorShow)
            PB->cursorShow(PB, FALSE);
        present_invalidate(ptrCard);         /* its composed frame drops the pointer */
        loadedDX = loadedDY = -1;            /* the new board has no image yet */
    }
    ptrCard = c;
    vpOn = vp;
    load_colours(vp);
    dirtyImage = TRUE;
    swDirty = TRUE;
    on = TRUE;
    if (haveImage) {
        apply();
        if (hardware_pointer()) PB->cursorShow(PB, TRUE);
    }
}

/* The native display took over (lock held). */
void pointer_off(void)
{
    sw_hide();
    if (on && PB->cursorShow)
        PB->cursorShow(PB, FALSE);
    on = FALSE;
    vpOn = NULL;
}

/* is the pointer on card c (the board of the screen in front)? */
BOOL pointer_is_card(const struct PrismCard *c)
{
    return c == ptrCard;
}

/* Palette of the screen on the card changed (lock held). */
void pointer_colours(struct ViewPort *vp)
{
    if (on && vp == vpOn) {
        load_colours(vp);
        dirtyImage = TRUE;
        swDirty = TRUE;
        apply();
    }
}

/* PrismD's main loop, every tick. */
void pointer_tick(void)
{
    /* the lock first: pointer_software() looks at the screens */
    ObtainSemaphore(&lock);
    if (on && prism_autoscroll(ptrCard, posX, posY))   /* an oversized screen follows the pointer */
        dirtyPos = TRUE;
    if (on) {
        /* a span screen: the pointer goes over to the board whose half it is on */
        WORD ox;
        struct PrismCard *sc = prism_span_card(posX, &ox);
        if (sc && sc != ptrCard)
            pointer_on(vpOn, sc);
    }
    if ((on && (dirtyPos || dirtyImage || pointer_software())) || swOn) {
        if (on && haveImage) {
            apply();
            if (hardware_pointer()) PB->cursorShow(PB, TRUE);
        }
        sw_tick();
    }
    UNLOCK();
}

/* A move (from input.device) that found the lock taken: whoever releases
 * it next applies the move (pointer_catchup), instead of the pointer
 * waiting for PrismD's next tick - under heavy disk use PrismD's own task
 * gets the CPU late, and the pointer lagged (issue #1, 2026-10-09). */
volatile UBYTE pointerPending;

static void try_apply(void)
{
    if (!on || !haveImage)
        return;
    if (AttemptSemaphore(&lock)) {
        pointerPending = 0;
        apply();
        if (hardware_pointer()) PB->cursorShow(PB, TRUE);
        UNLOCK();
    } else
        pointerPending = 1;
}

void pointer_catchup(void)
{
    try_apply();
}

/* ---- patches -------------------------------------------------------- */

static WORD logged;
static WORD hot;                 /* sprite position minus the mouse position */
static WORD hotX;                /* ... across, in pixels of the image */
static UBYTE hotUnit = 1;        /* Intuition's X for a pixel of the image */

/* MoveSprite(vp a0, sprite a1, x d0, y d1) */
LONG h_MoveSprite(struct Regs *r)
{
    struct SimpleSprite *s = (struct SimpleSprite *)r->a[1];
    WORD spriteX = RW(0);        /* call_regs puts the result into d0 */
    call_regs(o_MoveSprite, r);
    if (s && s->num == 0) {
        struct Screen *fs = IntuitionBase->FirstScreen;
        WORD x, y = RW(1);
        /* Intuition's sprite position is right relative to the ViewPort it
         * names (the mouse position minus the hot spot). Only the hot spot
         * is taken from here: the position is Intuition's own mouse position,
         * which is on the display whatever screen the pointer is over: the
         * sprite position is relative to the screen named, which below a
         * dragged screen is the one behind (the pointer went to x 0 or off
         * the picture), and while a screen is dragged Intuition places the
         * sprite before it moves the screen (the pointer ran a step
         * behind). Issue #1, beta 5. */
        if (fs && r->a[0] == (LONG)&fs->ViewPort) {
            /* a hot spot is a small offset, mostly up/left; mid-drag the
             * sprite position is a step stale and gives something else. The
             * image may start right of or below the mouse too: Intuition
             * puts a SetPointer image one lores pixel right of its XOffset,
             * and pointerclass takes offsets above 0. Leaving those out kept
             * the hot spot of the pointer before (2026-12-31). */
            WORD h = y - fs->MouseY;
            if (h > -64 && h < 16)              /* sprites go up to 64 rows */
                hot = h;
            /* across, Intuition counts in the pointer's resolution: 4 a
             * pixel for a lores pointer, 2 for a hires one */
            h = spriteX - fs->MouseX;
            if (h > -64 * hotUnit && h < 16 * hotUnit)
                hotX = h / hotUnit;
        }
        if (ptrMirror && fs == ptrMirror) {
            x = (fs->MouseX + hot) * ptrMirrorScale;
            y = (fs->MouseY + hot) * ptrMirrorScale;
        } else {
            x = IntuitionBase->MouseX + hotX * imgScale;
            y = IntuitionBase->MouseY + hot * imgScale;
        }
        if (logged < 20 && (x != posX || y != posY)) {
            logged++;
            dbg("MoveSprite -> %d,%d\n", x, y);
        }
        posX = x;
        posY = y;
        dirtyPos = TRUE;
        swDirty = TRUE;
        try_apply();
    }
    return 1;
}

/* ChangeSprite(vp a0, sprite a1, newData a2) */
LONG h_ChangeSprite(struct Regs *r)
{
    struct SimpleSprite *s = (struct SimpleSprite *)r->a[1];
    call_regs(o_ChangeSprite, r);
    if (s && s->num == 0) {
        dbg("ChangeSprite h=%u\n", s->height);
        hotUnit = 1;
        decode((const UWORD *)r->a[2], s->height, 1, FALSE);
        try_apply();
    }
    return 1;
}

/* ChangeExtSpriteA(vp a0, old a1, new a2, tags a3) */
LONG h_ChangeExtSpriteA(struct Regs *r)
{
    struct ExtSprite *n = (struct ExtSprite *)r->a[2];
    call_regs(o_ChangeExtSpriteA, r);
    if (n && n->es_SimpleSprite.num == 0) {
        UBYTE res = pointer_resolution((struct ViewPort *)r->a[0]);
        /* (es_flags: SPRITE_ATTACHED would mean a 16-colour pair; OS 3.2's
         * pointerclass never sets it - a four-plane pointer bitmap arrives
         * as two planes, checked 2026-10-12, so there is nothing more to show) */
        dbg("ChangeExtSprite h=%u ww=%u flags=%x x=%d y=%d\n", n->es_SimpleSprite.height,
            n->es_wordwidth, n->es_flags, n->es_SimpleSprite.x, n->es_SimpleSprite.y);
        hotUnit = res == SPRITERESN_140NS ? 4 : res == SPRITERESN_70NS ? 2 : 1;
        /* a lores image has half the pixels in each direction: 16x24 next to
         * 32x48. No resolution asked for: one screen pixel a pixel */
        decode(n->es_SimpleSprite.posctldata, n->es_SimpleSprite.height, n->es_wordwidth,
               res == SPRITERESN_140NS);
        try_apply();
    }
    return 1;
}
