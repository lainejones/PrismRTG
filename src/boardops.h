/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Stefan Reinauer
 * Copyright (C) 2026 Laine Jones */
#ifndef PRISM_BOARDOPS_H
#define PRISM_BOARDOPS_H
#include "prismboard.h"
#include <graphics/gfx.h>

/* DECLINED guarantees no writes. FAILED may have modified the destination;
 * the driver must stop its engine before returning. PR_RETRY reports a
 * recovered failure that disabled only the affected operation. Overwrites
 * can replay either failure; overlapping copies and RMW operations cannot. */
enum PrismResult { PR_DECLINED = 0, PR_DONE = 1, PR_FAILED = 2, PR_RETRY = 3 };
#define PSF_VRAM 1
struct PrismSurface {
    UBYTE *memory;               /* stable CPU view, possibly a shadow */
    ULONG offset, allocation;    /* logical VRAM offset and allocation size */
    ULONG pitch;
    UWORD width, height;
    UBYTE format, bpp;
    UWORD flags;
};
struct PrismPlanar {
    const struct BitMap *bitmap;
    const ULONG *colours;         /* 256 entries of 0x00RRGGBB, or NULL */
    const UWORD *pens16;          /* optional packed 16-bit pen overrides */
};
struct PrismOps {
    enum PrismResult (*fill)(struct PrismBoard *, const struct PrismSurface *,
        UWORD, UWORD, UWORD, UWORD, ULONG);
    enum PrismResult (*copy)(struct PrismBoard *, const struct PrismSurface *,
        const struct PrismSurface *, UWORD, UWORD, UWORD, UWORD, UWORD, UWORD);
    enum PrismResult (*expand)(struct PrismBoard *, const struct PrismSurface *,
        UWORD, UWORD, UWORD, UWORD, const UBYTE *, ULONG, ULONG, ULONG, BOOL);
    enum PrismResult (*line)(struct PrismBoard *, const struct PrismSurface *,
        WORD, WORD, WORD, WORD, ULONG);
    enum PrismResult (*planar)(struct PrismBoard *, const struct PrismPlanar *,
        const struct PrismSurface *, UWORD, UWORD, UWORD, UWORD, UWORD, UWORD,
        UBYTE, UBYTE);            /* minterm and plane mask */
    ULONG (*pitch)(struct PrismBoard *, UWORD, UWORD, UBYTE); /* full format */
    /* Transfer a range between stable CPU storage and device memory. The
     * driver controls aperture/bank changes. Caller holds the board lock. */
    BOOL (*allocate)(struct PrismBoard *, struct PrismSurface *);
    void (*release)(struct PrismBoard *, ULONG);
    BOOL (*read)(struct PrismBoard *, const struct PrismSurface *, ULONG, APTR, ULONG);
    BOOL (*write)(struct PrismBoard *, const struct PrismSurface *, ULONG, const void *, ULONG);
    /* Added in 1.2 (append-only; BOARD_CAN tells whether a driver has it):
     * a rectangle from one surface combined into another with a BltBitMap
     * minterm (its upper four bits; bitwise on the pixel data, as the
     * Amiga blitter and Picasso96's BlitRectNoMaskComplete do). Layers
     * swaps a moving smart-refresh window with its backing store by three
     * XOR blits (0x6A) - on the CPU that meant reading both from VRAM.
     * Source and destination never overlap: two of our bitmaps, or two
     * rectangles of one that the caller checked. */
    enum PrismResult (*rop)(struct PrismBoard *, const struct PrismSurface *,
        const struct PrismSurface *, UWORD, UWORD, UWORD, UWORD, UWORD, UWORD, UBYTE);
    /* Added in 1.5: planar as above, written only where a mask plane's bit
     * is set (BltMaskBitMapRastPort). The mask has the source's bit
     * positions: row sy+r of the rectangle at mask + (sy+r) * maskBpr, from
     * bit sx. The minterm is a copy (0xc0). A driver declines when its board
     * can't (the ZZ9000 before its firmware has OP_P2D_MASK). */
    enum PrismResult (*planarMask)(struct PrismBoard *, const struct PrismPlanar *,
        const struct PrismSurface *, UWORD, UWORD, UWORD, UWORD, UWORD, UWORD,
        UBYTE, const UBYTE *, ULONG);   /* plane mask, mask plane, its row size */
    /* Added in 1.6: DrawEllipse's outline (DrawCircle is a macro for it),
     * solid, in colour (the pixel as the 68k stores it, as for line).
     * Centre (cx, cy) and radii a, b >= 0; the dots are graphics.library's,
     * exactly those ellipse_walk (ellipse.h) gives, each once. Only the
     * dots inside x0..x1, y0..y1 are drawn: that rectangle lies inside the
     * surface, the centre and the rest of the ellipse need not. A driver
     * whose board can't draw it, or only part, declines (no writes). */
    enum PrismResult (*ellipse)(struct PrismBoard *, const struct PrismSurface *,
        WORD, WORD, UWORD, UWORD, UWORD, UWORD, UWORD, UWORD, ULONG);
    /* Added in 1.6: RectFill with an area pattern, one clip rectangle
     * x, y, w, h of the surface. rows holds the pattern's nrows words
     * (a power of two, 1 to 256), bit 15 the leftmost pixel. Pixel
     * (x + i, y + j) takes bit 15 - ((xoff + i) & 15) of row
     * (yoff + j) & (nrows - 1): a set bit is fg, a clear one bg, or left
     * as it is when transparent (JAM1). xoff < 16 and yoff < nrows; fg and
     * bg are pixels as for expand. PrismD has already applied INVERSVID to
     * the rows; complement and partial write masks never reach the driver.
     * A driver that can't, declines (no writes). */
    enum PrismResult (*pattern)(struct PrismBoard *, const struct PrismSurface *,
        UWORD, UWORD, UWORD, UWORD, const UWORD *, UWORD, UWORD, UWORD,
        ULONG, ULONG, BOOL);
    /* Added in 1.6: a rectangle blended into the destination with one
     * alpha for all of it (a tint, a fade step, a blit with a global
     * alpha). src is a surface of the destination's format, its rectangle
     * at sx, sy not overlapping the destination's - or NULL, and then
     * every pixel's source is colour, 0x00RRGGBB (not a pixel: the blend
     * works on 8-bit channels). alpha is 1 to 254; 0 and 255 never reach
     * the driver. Never an 8-bit surface.
     * The result must be the CPU's, to the bit (cgx.c's blend, div.h's
     * blend1): each pixel's red, green and blue as 8-bit values - a 5-bit
     * channel v is (v << 3) | (v >> 2), a 6-bit one (v << 2) | (v >> 4) -
     * then per channel (d * (255 - alpha) + s * alpha) / 255 rounded to
     * the nearest, and the top 5 or 6 bits of that stored. The unused or
     * alpha byte of a 32-bit pixel stays as it is. A board that blends by
     * another rule, or in 5-bit channels, declines (no writes): the same
     * picture on every board is worth more than the speed. */
    enum PrismResult (*blend)(struct PrismBoard *, const struct PrismSurface *,
        const struct PrismSurface *, UWORD, UWORD, UWORD, UWORD, UWORD, UWORD,
        ULONG, UBYTE);            /* dst, src or NULL, sx, sy, dx, dy, w, h, colour, alpha */
#ifdef PRISM_ABI_PROBE
    BOOL (*future)(struct PrismBoard *);     /* test only: an operation added later */
#endif
};
#define PRISM_OPS_ABI 1
#define PRISM_OPS_SIZE sizeof(struct PrismOps)

/* PBF_* board flags: prismboard.h */

UBYTE board_bpp(UBYTE format);
BOOL board_rect(const struct PrismSurface *, UWORD, UWORD, UWORD, UWORD);
enum PrismResult board_fill(struct PrismBoard *, const struct PrismSurface *,
    UWORD, UWORD, UWORD, UWORD, ULONG);
enum PrismResult board_copy(struct PrismBoard *, const struct PrismSurface *,
    const struct PrismSurface *, UWORD, UWORD, UWORD, UWORD, UWORD, UWORD);
enum PrismResult board_rop(struct PrismBoard *, const struct PrismSurface *,
    const struct PrismSurface *, UWORD, UWORD, UWORD, UWORD, UWORD, UWORD, UBYTE);
enum PrismResult board_expand(struct PrismBoard *, const struct PrismSurface *,
    UWORD, UWORD, UWORD, UWORD, const UBYTE *, ULONG, ULONG, ULONG, BOOL);
enum PrismResult board_line(struct PrismBoard *, const struct PrismSurface *,
    WORD, WORD, WORD, WORD, ULONG);
enum PrismResult board_planar(struct PrismBoard *, const struct PrismPlanar *,
    const struct PrismSurface *, UWORD, UWORD, UWORD, UWORD, UWORD, UWORD, UBYTE, UBYTE);
enum PrismResult board_planar_mask(struct PrismBoard *, const struct PrismPlanar *,
    const struct PrismSurface *, UWORD, UWORD, UWORD, UWORD, UWORD, UWORD, UBYTE,
    const UBYTE *, ULONG);
enum PrismResult board_ellipse(struct PrismBoard *, const struct PrismSurface *,
    WORD, WORD, UWORD, UWORD, UWORD, UWORD, UWORD, UWORD, ULONG);
enum PrismResult board_pattern(struct PrismBoard *, const struct PrismSurface *,
    UWORD, UWORD, UWORD, UWORD, const UWORD *, UWORD, UWORD, UWORD, ULONG, ULONG, BOOL);
enum PrismResult board_blend(struct PrismBoard *, const struct PrismSurface *,
    const struct PrismSurface *, UWORD, UWORD, UWORD, UWORD, UWORD, UWORD, ULONG, UBYTE);
/* The bytes of one plane's row. An interleaved bitmap's BytesPerRow spans
 * all its planes; graphics.library doesn't mark it in Flags (GetBitMapAttr
 * works it out), what tells it is the planes lying a row apart. */
static inline ULONG plane_row(const struct BitMap *bm)
{
    ULONG row = bm->BytesPerRow, one;
    if (bm->Depth < 2)
        return row;
    one = (ULONG)bm->Planes[1] - (ULONG)bm->Planes[0];
    return one < row && one * bm->Depth == row ? one : row;
}
#endif
