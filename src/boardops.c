/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Stefan Reinauer
 * Copyright (C) 2026 Laine Jones */
#include <stddef.h>
#include "boardops.h"

UBYTE board_bpp(UBYTE f)
{
    if (f >= PF_COUNT) return 0;
    return f == PF_CLUT8 ? 1 : f == PF_RGB24 || f == PF_BGR24 ? 3 :
        f == PF_ARGB32 || f == PF_BGRA32 || f == PF_RGBA32 ? 4 : 2;
}
BOOL board_rect(const struct PrismSurface *s, UWORD x, UWORD y, UWORD w, UWORD h)
{
    return s && w && h && s->bpp && s->bpp == board_bpp(s->format) &&
        (ULONG)x+w <= s->width && (ULONG)y+h <= s->height &&
        s->pitch >= (ULONG)s->width*s->bpp &&
        s->height && (ULONG)s->pitch * s->height <= s->allocation;
}
static enum PrismResult finish(struct PrismBoard *b, enum PrismResult r)
{
    if (r == PR_RETRY) {
        b->faults++;
        return r;
    }
    if (r != PR_DONE && r != PR_DECLINED) {
        b->flags |= PBF_ACCEL_BROKEN;
        b->faults++;
        return PR_FAILED;
    }
    return r;
}
static BOOL ready(struct PrismBoard *b, const struct PrismSurface *s)
{
    return !(b->flags & (PBF_ACCEL_BROKEN | PBF_SOFTWARE | PBF_PRESENT)) && (s->flags & PSF_VRAM);
}
enum PrismResult board_fill(struct PrismBoard *b, const struct PrismSurface *s,
    UWORD x, UWORD y, UWORD w, UWORD h, ULONG c)
{
    if (!board_rect(s,x,y,w,h) || !ready(b,s)) return PR_DECLINED;
    if (!b->ops || !b->ops->fill) return PR_DECLINED;
    return finish(b,b->ops->fill(b,s,x,y,w,h,c));
}
enum PrismResult board_copy(struct PrismBoard *b, const struct PrismSurface *s,
    const struct PrismSurface *d, UWORD sx,UWORD sy,UWORD dx,UWORD dy,UWORD w,UWORD h)
{
    if (!board_rect(s,sx,sy,w,h) || !board_rect(d,dx,dy,w,h) ||
        !ready(b,s) || !ready(b,d) || s->format != d->format) return PR_DECLINED;
    if (!b->ops || !b->ops->copy) return PR_DECLINED;
    return finish(b,b->ops->copy(b,s,d,sx,sy,dx,dy,w,h));
}
enum PrismResult board_rop(struct PrismBoard *b, const struct PrismSurface *s,
    const struct PrismSurface *d, UWORD sx,UWORD sy,UWORD dx,UWORD dy,UWORD w,UWORD h,UBYTE mt)
{
    if (!board_rect(s,sx,sy,w,h) || !board_rect(d,dx,dy,w,h) ||
        !ready(b,s) || !ready(b,d) || s->format != d->format) return PR_DECLINED;
    /* a driver built before the operation existed has a shorter table */
    if (!b->ops || offsetof(struct PrismOps, rop) >= b->opsSize || !b->ops->rop) return PR_DECLINED;
    return finish(b,b->ops->rop(b,s,d,sx,sy,dx,dy,w,h,mt));
}
enum PrismResult board_expand(struct PrismBoard *b,const struct PrismSurface *d,
    UWORD x,UWORD y,UWORD w,UWORD h,const UBYTE *src,ULONG mod,ULONG fg,ULONG bg,BOOL tr)
{
    if (!board_rect(d,x,y,w,h) || !ready(b,d) || !src || mod < ((ULONG)w+7)/8)
        return PR_DECLINED;
    if (!b->ops || !b->ops->expand) return PR_DECLINED;
    return finish(b,b->ops->expand(b,d,x,y,w,h,src,mod,fg,bg,tr));
}
enum PrismResult board_line(struct PrismBoard *b,const struct PrismSurface *d,
    WORD x,WORD y,WORD dx,WORD dy,ULONG c)
{
    LONG x1=(LONG)x+dx,y1=(LONG)y+dy;
    if (!board_rect(d,0,0,1,1) || x<0 || y<0 || x1<0 || y1<0 || x>=d->width || y>=d->height ||
        x1>=d->width || y1>=d->height || !ready(b,d)) return PR_DECLINED;
    if (!b->ops || !b->ops->line) return PR_DECLINED;
    return finish(b,b->ops->line(b,d,x,y,dx,dy,c));
}
enum PrismResult board_planar(struct PrismBoard *b,const struct PrismPlanar *s,
    const struct PrismSurface *d,UWORD sx,UWORD sy,UWORD dx,UWORD dy,UWORD w,UWORD h,
    UBYTE minterm,UBYTE mask)
{
    ULONG row;
    if (!s || !s->bitmap || !s->bitmap->Depth || s->bitmap->Depth>8 ||
        !board_rect(d,dx,dy,w,h) || !ready(b,d) || !b->ops || !b->ops->planar)
        return PR_DECLINED;
    row=plane_row(s->bitmap);
    if ((ULONG)sx+w>row*8 || (ULONG)sy+h>s->bitmap->Rows) return PR_DECLINED;
    return finish(b,b->ops->planar(b,s,d,sx,sy,dx,dy,w,h,minterm,mask));
}
enum PrismResult board_planar_mask(struct PrismBoard *b,const struct PrismPlanar *s,
    const struct PrismSurface *d,UWORD sx,UWORD sy,UWORD dx,UWORD dy,UWORD w,UWORD h,
    UBYTE mask,const UBYTE *mplane,ULONG mbpr)
{
    ULONG row;
    if (!s || !s->bitmap || !s->bitmap->Depth || s->bitmap->Depth>8 || !mplane ||
        mbpr < ((ULONG)sx+w+7)/8 || !board_rect(d,dx,dy,w,h) || !ready(b,d))
        return PR_DECLINED;
    /* a driver built before the operation existed has a shorter table */
    if (!b->ops || offsetof(struct PrismOps, planarMask) >= b->opsSize || !b->ops->planarMask)
        return PR_DECLINED;
    row=plane_row(s->bitmap);
    if ((ULONG)sx+w>row*8 || (ULONG)sy+h>s->bitmap->Rows) return PR_DECLINED;
    return finish(b,b->ops->planarMask(b,s,d,sx,sy,dx,dy,w,h,mask,mplane,mbpr));
}
enum PrismResult board_ellipse(struct PrismBoard *b,const struct PrismSurface *d,
    WORD cx,WORD cy,UWORD a,UWORD bb,UWORD x0,UWORD y0,UWORD x1,UWORD y1,ULONG c)
{
    if (x1<x0 || y1<y0 || !board_rect(d,x0,y0,x1-x0+1,y1-y0+1) || !ready(b,d))
        return PR_DECLINED;
    /* a driver built before the operation existed has a shorter table */
    if (!b->ops || offsetof(struct PrismOps, ellipse) >= b->opsSize || !b->ops->ellipse)
        return PR_DECLINED;
    return finish(b,b->ops->ellipse(b,d,cx,cy,a,bb,x0,y0,x1,y1,c));
}
/* a pattern the operation can take: rows, nrows a power of two up to 256,
 * the first pixel's bit and row inside the pattern */
static BOOL pattern_ok(const UWORD *rows,UWORD nrows,UWORD xoff,UWORD yoff)
{
    return rows && nrows && nrows <= 256 && !(nrows & (nrows-1)) && xoff < 16 && yoff < nrows;
}
enum PrismResult board_pattern(struct PrismBoard *b,const struct PrismSurface *d,
    UWORD x,UWORD y,UWORD w,UWORD h,const UWORD *rows,UWORD nrows,UWORD xoff,UWORD yoff,
    ULONG fg,ULONG bg,BOOL tr)
{
    if (!board_rect(d,x,y,w,h) || !ready(b,d) || !pattern_ok(rows,nrows,xoff,yoff))
        return PR_DECLINED;
    /* a driver built before the operation existed has a shorter table */
    if (!b->ops || offsetof(struct PrismOps, pattern) >= b->opsSize || !b->ops->pattern)
        return PR_DECLINED;
    return finish(b,b->ops->pattern(b,d,x,y,w,h,rows,nrows,xoff,yoff,fg,bg,tr));
}
/* s NULL: a constant colour. Else a surface of d's format, and inside one
 * surface the two rectangles apart. */
enum PrismResult board_blend(struct PrismBoard *b,const struct PrismSurface *d,
    const struct PrismSurface *s,UWORD sx,UWORD sy,UWORD dx,UWORD dy,UWORD w,UWORD h,
    ULONG colour,UBYTE alpha)
{
    if (!board_rect(d,dx,dy,w,h) || d->bpp < 2 || !alpha || alpha == 255 || !ready(b,d))
        return PR_DECLINED;
    if (s) {
        if (!board_rect(s,sx,sy,w,h) || s->format != d->format || !ready(b,s))
            return PR_DECLINED;
        if (s->offset == d->offset && sx < dx+w && dx < sx+w && sy < dy+h && dy < sy+h)
            return PR_DECLINED;
    }
    /* a driver built before the operation existed has a shorter table */
    if (!b->ops || offsetof(struct PrismOps, blend) >= b->opsSize || !b->ops->blend)
        return PR_DECLINED;
    return finish(b,b->ops->blend(b,d,s,sx,sy,dx,dy,w,h,colour & 0xffffffUL,alpha));
}

/* ---- defaults for the optional board callbacks --------------------------
 * A driver with only setMode and setDisplayStart gets these. */
static BOOL default_checkMode(struct PrismBoard *b, struct PrismMode *m)
{
    UBYTE bpp = board_bpp(m->format);
    if (!bpp || !(b->formats & PF_BIT(m->format)))
        return FALSE;
    if (!m->width || !m->height || m->width > b->maxWidth || m->height > b->maxHeight)
        return FALSE;
    m->bytesPerRow = (ULONG)m->width * bpp;
    return TRUE;
}
static void default_setPalette(struct PrismBoard *b, UWORD first, UWORD count, const UBYTE *rgb)
{
    (void)b; (void)first; (void)count; (void)rgb;
}
static void default_setSwitch(struct PrismBoard *b, BOOL rtg)
{
    (void)b; (void)rtg;
}
static void default_nothing(struct PrismBoard *b)
{
    (void)b;
}
void board_defaults(struct PrismBoard *b)
{
    /* a driver linked into the program (PrismTest, the host tests) has the
     * program's own operation table; a module filled opsSize in already */
    if (b->ops && !b->opsSize) b->opsSize = sizeof(struct PrismOps);
    if (!b->checkMode)  b->checkMode  = default_checkMode;
    if (!b->setPalette) b->setPalette = default_setPalette;
    if (!b->setSwitch)  b->setSwitch  = default_setSwitch;
    if (!b->waitVBlank) b->waitVBlank = default_nothing;
    if (!b->shutdown)   b->shutdown   = default_nothing;
}
