/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * drv_minimig.c - the RTG frame buffer of the MiSTer Minimig-AGA core.
 *
 * Written from docs/minimig-hw.md: the core's own source
 * (MiSTer-devel/Minimig-AGA_MiSTer, rtl/rtg.v and sys/ascal.vhd) and the
 * register use of its MiSTer.card P96 driver - facts only, no code taken
 * over. BOARD=MINIMIG; Auto finds it too once MINIMIG.driver is in
 * LIBS:Prism.
 *
 * The hardware:
 *   - 8 MB of the DE10-Nano's DDR as the frame buffer, shown by the MiSTer
 *     scaler instead of the Amiga picture, scaled to the HDMI mode set in
 *     MiSTer.ini: a size, a format, a row length and a start address are
 *     all there is to a mode (no timing, no pixel clock)
 *   - a Zorro III board (0x139C/0x30) with the frame buffer in its low
 *     8 MB and the registers at +$800100; older cores have them at fixed
 *     addresses ($02000000, $B80100)
 *   - a 256-entry palette, 8/15/16/24/32-bit pixels in PC byte order or
 *     with red and blue exchanged
 *   - no sprite, no vertical blank status: the start address is taken at
 *     the scaler's own vertical sync, so it never tears
 *   - on newer cores a versioned RTG blitter for fill/copy/line/template/
 *     planar operations; capability words identify each operation
 *
 * Built with -DMINIMIG_FAKE (tools/mkdriver.sh MINIMIGFAKE ...), the
 * registers are an array and 4 MB of fast RAM is the frame buffer: PrismD
 * runs on it in an emulator, which checks everything but the picture.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/execbase.h>
#include <libraries/configvars.h>
#include <proto/exec.h>
#include <proto/expansion.h>
#include <stdio.h>
#include <string.h>
#include "boardops.h"
#ifdef PRISM_DRIVER_MODULE
#include "driver_module.h"
#endif
#ifndef MINIMIG_FAKE
#include "minimig_mmu.h"
#endif

#define MM_MFR          0x139C
#define MM_PROD_RTG     0x30
#define MM_REGS_OFF     0x800100UL  /* registers, from the board's base   */
#define MM_VRAM_SIZE    0x800000UL  /* the low 8 MB of the board          */
#define MM_LEGACY_VRAM  0x02000000UL /* older cores' fixed addresses      */
#define MM_LEGACY_REGS  0x00B80100UL
#define MM_FB_PHYS      0x27000000UL /* the frame buffer in the scaler's DDR map */

/* registers (16-bit), offsets from the register base */
#define R_ADDR_HI   0x00
#define R_ADDR_LO   0x02
#define R_FORMAT    0x04
#define R_ENABLE    0x06
#define R_HSIZE     0x08
#define R_VSIZE     0x0A
#define R_STRIDE    0x0C
#define R_ID        0x0E
#define R_CLUT      0x300       /* 256 longwords $00RRGGBB              */
#define MM_ID       0x5001

/* docs/rtg_blitter.md: versioned descriptor ABI */
#define R_BLT_CAPS  0x10
#define R_BLT_VER   0x12
#define R_BLT_STAT  0x14
#define R_BLT_MAXW  0x16
#define R_BLT_MAXH  0x18
#define R_BLT_CMD   0x1A
#define R_BLT_FLAGS 0x1C
#define R_BLT_SRC   0x20
#define R_BLT_DST   0x24
#define R_BLT_SSTR  0x28
#define R_BLT_DSTR  0x2A
#define R_BLT_W     0x2C
#define R_BLT_H     0x2E
#define R_BLT_ARG0  0x30
#define R_BLT_ARG1  0x34
#define R_BLT_AUX0  0x38
#define R_BLT_AUX1  0x3C

#define MM_BLT_VER      0x0100
#define BC_FILL         0x01
#define BC_COPY         0x02
#define BC_LINE         0x03
#define BC_TEMPLATE     0x04
#define BC_PLANAR       0x05
#define BC_ABORT        0x00
#define BF_REVERSE      0x04
#define BF_TRANSPARENT  0x08
#define BLT_CAP_FILL    0x01
#define BLT_CAP_COPY    0x02
#define BLT_CAP_LINE    0x04
#define BLT_CAP_TEMPLATE 0x08
#define BLT_CAP_PLANAR  0x10
#define BLT_STATUS_BUSY 0x01
#define MM_BLT_MAX_PLANAR_W 8192
/* Smaller jobs decline: the CPU is done with them before the blitter has
 * been set up and the core's cache invalidated (which every blit does). */
#define MM_BLT_MIN  512
#define MM_BLT_SPIN 0x400000UL  /* busy polls before giving up (seconds) */
#ifdef MINIMIG_FAKE
#define MM_STAGE_SIZE 0x2000UL
#else
#define MM_STAGE_SIZE 0x10000UL
#endif

/* FORMAT: bits 2:0 depth, bit 3 1-5-5-5, bit 4 red and blue exchanged */
#define FMT_8       0x03
#define FMT_16      0x04
#define FMT_24      0x05
#define FMT_32      0x06
#define FMT_555     0x08
#define FMT_SWAPRB  0x10

#define MM_MAX_W    2048        /* what the P96 driver offers; the scaler holds 2304 */
#define MM_MAX_H    2048
#define MM_MAX_STRIDE 16383     /* STRIDE is 14 bits                    */
#define MM_ALIGN    16          /* the scaler's word: rows and starts on it */

struct MinimigPriv {
    volatile UBYTE *regs;
    UWORD format;               /* FORMAT of the mode on display, 0 = none */
    UWORD addrHi;               /* the start address's high word as written */
    UWORD bltCaps, bltMaxW, bltMaxH;
    UBYTE *stageBuf;            /* fast-RAM tile buffer for planar packing */
    UBYTE down;                 /* shut down: the Amiga picture is shown */
#ifdef MINIMIG_FAKE
    UBYTE *fakeVram;
#endif
};
static struct MinimigPriv priv;

#ifdef MINIMIG_FAKE
#ifndef MM_FAKE_SIZE
#define MM_FAKE_SIZE (4UL << 20)
#endif
static UWORD fakeRegs[0x400];
#endif

#define W16(p, off, v) (*(volatile UWORD *)((p)->regs + (off)) = (UWORD)(v))
#define R16(p, off)    (*(volatile UWORD *)((p)->regs + (off)))
#define W32(p, off, v) (*(volatile ULONG *)((p)->regs + (off)) = (ULONG)(v))
#define R32(p, off)    (*(volatile ULONG *)((p)->regs + (off)))

#ifdef MINIMIG_FAKE
/* set before the probe: the fake core has the blitter, done in software */
static UBYTE fakeBlitter;
static void mm_fake_blit(struct MinimigPriv *p);
#endif

/* the FORMAT value for a PrismRTG pixel format; 0 = not shown (docs/minimig-hw.md 3) */
static UWORD mm_format(UBYTE pf)
{
    switch (pf) {
    case PF_CLUT8:    return FMT_8;
    case PF_RGB565LE: return FMT_16 | FMT_SWAPRB;
    case PF_BGR565LE: return FMT_16;
    case PF_RGB555LE: return FMT_16 | FMT_555 | FMT_SWAPRB;
    case PF_BGR555LE: return FMT_16 | FMT_555;
    case PF_RGB24:    return FMT_24;
    case PF_BGR24:    return FMT_24 | FMT_SWAPRB;
    case PF_RGBA32:   return FMT_32;
    case PF_BGRA32:   return FMT_32 | FMT_SWAPRB;
    }
    return 0;
}

/* rows on the scaler's 16-byte word, so that every row of a bitmap on
 * display starts on one (a start off it can lose a row's last pixels) */
static ULONG mm_bpr(struct PrismBoard *b, UWORD w, UWORD h, UBYTE bpp)
{
    (void)b; (void)h;
    return ((ULONG)w * bpp + MM_ALIGN - 1) & ~(ULONG)(MM_ALIGN - 1);
}

/* Any size up to the limits: the scaler takes it as it is and scales it
 * to the HDMI mode, whose refresh is MiSTer.ini's. */
static BOOL mm_CheckMode(struct PrismBoard *b, struct PrismMode *m)
{
    UBYTE bpp = board_bpp(m->format);
    if (!bpp || !(b->formats & PF_BIT(m->format)) || !mm_format(m->format))
        return FALSE;
    if (m->width < 320 || m->height < 200 || m->width > b->maxWidth || m->height > b->maxHeight)
        return FALSE;
    if (m->refresh)
        return FALSE;
    /* no oversized (autoscroll) screens: a sideways pan would move the
     * start off the 16-byte word */
    if (m->pitchPixels && m->pitchPixels != m->width)
        return FALSE;
    m->bytesPerRow = mm_bpr(b, m->width, m->height, bpp);
    if (m->bytesPerRow > MM_MAX_STRIDE)
        return FALSE;
    return m->bytesPerRow * m->height <= b->vramSize;
}

/* The scaler copies the address at its vertical sync. A start whose
 * high word stays the same is one write, so it is never seen half done. */
static void mm_SetDisplayStart(struct PrismBoard *b, ULONG off)
{
    struct MinimigPriv *p = b->priv;
    ULONG a = MM_FB_PHYS + (off & ~(ULONG)(MM_ALIGN - 1));
    if ((UWORD)(a >> 16) != p->addrHi) {
        p->addrHi = (UWORD)(a >> 16);
        W16(p, R_ADDR_HI, p->addrHi);
    }
    W16(p, R_ADDR_LO, (UWORD)a);
}

static BOOL mm_SetMode(struct PrismBoard *b, struct PrismMode *m)
{
    struct MinimigPriv *p = b->priv;
    if (!mm_CheckMode(b, m))
        return FALSE;
    p->format = mm_format(m->format);
    W16(p, R_FORMAT, p->format);
    W16(p, R_HSIZE, m->width);
    W16(p, R_VSIZE, m->height);
    W16(p, R_STRIDE, m->bytesPerRow);
    /* No printf here: a mode set runs in whoever called LoadView, which can
     * be input.device's task, and a DOS Write() from a task never returns. */
    if (!p->down)
        W16(p, R_ENABLE, 1);
    return TRUE;
}

/* the high word first: its low byte (red) is held until the low word */
static void mm_SetPalette(struct PrismBoard *b, UWORD first, UWORD count, const UBYTE *rgb)
{
    struct MinimigPriv *p = b->priv;
    UWORD i;
    for (i = 0; i < count && first + i < 256; i++, rgb += 3)
        W32(p, R_CLUT + 4 * (first + i),
            ((ULONG)rgb[0] << 16) | ((ULONG)rgb[1] << 8) | rgb[2]);
}

/* ENABLE: the scaler shows the frame buffer, or the Amiga's own picture */
static void mm_SetSwitch(struct PrismBoard *b, BOOL rtg)
{
    struct MinimigPriv *p = b->priv;
    p->down = !rtg;
    W16(p, R_ENABLE, rtg && p->format ? 1 : 0);
}

static void mm_Shutdown(struct PrismBoard *b)
{
    struct MinimigPriv *p = b->priv;
    W16(p, R_ENABLE, 0);
    p->down = TRUE;
    if (p->stageBuf) {
        FreeVec(p->stageBuf);
        p->stageBuf = NULL;
    }
}

/* ---- the blitter ------------------------------------------------------- */
static enum PrismResult mm_blit(struct PrismBoard *b, UWORD op, UWORD flags,
                                ULONG src, ULONG dst, UWORD sstr, UWORD dstr,
                                UWORD w, UWORD h, ULONG arg0, ULONG arg1,
                                ULONG aux0, ULONG aux1)
{
    struct MinimigPriv *p = b->priv;
    ULONG n = MM_BLT_SPIN;
    UWORD status;
    if (b->flags & PBF_ACCEL_BROKEN)
        return PR_DECLINED;
    W16(p, R_BLT_FLAGS, flags);
    W32(p, R_BLT_SRC, src);
    W32(p, R_BLT_DST, dst);
    W16(p, R_BLT_SSTR, sstr);
    W16(p, R_BLT_DSTR, dstr);
    W16(p, R_BLT_W, w);
    W16(p, R_BLT_H, h);
    W32(p, R_BLT_ARG0, arg0);
    W32(p, R_BLT_ARG1, arg1);
    W32(p, R_BLT_AUX0, aux0);
    W32(p, R_BLT_AUX1, aux1);
    W16(p, R_BLT_CMD, op);
#ifdef MINIMIG_FAKE
    if (fakeBlitter)
        mm_fake_blit(p);
    else
        W16(p, R_BLT_STAT, BLT_STATUS_BUSY);
#endif
    while ((status = R16(p, R_BLT_STAT)) & BLT_STATUS_BUSY) {
        if (!--n) {
            W16(p, R_BLT_CMD, BC_ABORT);
#ifdef MINIMIG_FAKE
            W16(p, R_BLT_STAT, 0);
#endif
            n = MM_BLT_SPIN;
            while ((R16(p, R_BLT_STAT) & BLT_STATUS_BUSY) && --n)
                ;
            b->flags |= PBF_ACCEL_BROKEN;
            return PR_FAILED;
        }
    }
    if ((status >> 4) & 15) {
        b->flags |= PBF_ACCEL_BROKEN;
        return PR_FAILED;
    }
    return PR_DONE;
}

static BOOL mm_storage(struct PrismBoard *b, const struct PrismSurface *s)
{
    return !(b->flags & PBF_ACCEL_BROKEN) && (s->flags & PSF_VRAM) &&
           s->pitch <= MM_MAX_STRIDE &&
           s->offset <= b->vramSize && s->allocation <= b->vramSize - s->offset;
}

static BOOL mm_size(const struct MinimigPriv *p, ULONG wb, UWORD h)
{
    return wb && h && wb <= p->bltMaxW && h <= p->bltMaxH &&
           wb * h >= MM_BLT_MIN;
}

/* The pattern repeats every 4 bytes, so 8/16/32-bit pixels are one fill.
 * 24-bit: the CPU writes the first row and the blitter copies it to the
 * others (a source stride of 0). */
static enum PrismResult mm_fill(struct PrismBoard *b, const struct PrismSurface *d,
                                UWORD x, UWORD y, UWORD w, UWORD h, ULONG c)
{
    struct MinimigPriv *p = b->priv;
    ULONG wb = (ULONG)w * d->bpp, dst, pat;
    if (!(p->bltCaps & BLT_CAP_FILL) || !mm_storage(b, d) || !mm_size(p, wb, h))
        return PR_DECLINED;
    dst = d->offset + (ULONG)y * d->pitch + (ULONG)x * d->bpp;
    switch (d->bpp) {
    case 1: pat = (c & 0xff) * 0x01010101UL; break;
    case 2: pat = (c & 0xffff) * 0x00010001UL; break;
    case 4: pat = c; break;
    case 3: {
        volatile UBYTE *o = b->vram + dst;
        UWORD i;
        if (h < 2 || !(p->bltCaps & BLT_CAP_COPY))
            return PR_DECLINED;
        for (i = 0; i < w; i++, o += 3) {
            o[0] = (UBYTE)(c >> 16);
            o[1] = (UBYTE)(c >> 8);
            o[2] = (UBYTE)c;
        }
        return mm_blit(b, BC_COPY, 0, dst, dst + d->pitch, 0,
                       d->pitch, wb, h - 1, 0, 0, 0, 0);
    }
    default:
        return PR_DECLINED;
    }
    return mm_blit(b, BC_FILL, 0, 0, dst, 0, d->pitch, wb, h,
                   pat, 0, 0, 0);
}

/* Byte copies, so any format. The blitter reads a whole row before it
 * writes it, so rows may overlap themselves; for overlapping rows it goes
 * from the last one up when the destination lies after the source. */
static enum PrismResult mm_copy(struct PrismBoard *b, const struct PrismSurface *s,
                                const struct PrismSurface *d, UWORD sx, UWORD sy,
                                UWORD dx, UWORD dy, UWORD w, UWORD h)
{
    struct MinimigPriv *p = b->priv;
    ULONG wb = (ULONG)w * d->bpp, src, dst;
    UWORD flags = 0;
    if (!(p->bltCaps & BLT_CAP_COPY) || !mm_storage(b, s) ||
        !mm_storage(b, d) || s->bpp != d->bpp || !mm_size(p, wb, h))
        return PR_DECLINED;
    src = s->offset + (ULONG)sy * s->pitch + (ULONG)sx * s->bpp;
    dst = d->offset + (ULONG)dy * d->pitch + (ULONG)dx * d->bpp;
    if (s->offset == d->offset && s->pitch == d->pitch) {
        if (dst > src) {
            src += (ULONG)(h - 1) * s->pitch;
            dst += (ULONG)(h - 1) * d->pitch;
            flags |= BF_REVERSE;
        }
    } else if (s->offset + s->allocation > d->offset && d->offset + d->allocation > s->offset)
        return PR_DECLINED;
    return mm_blit(b, BC_COPY, flags, src, dst, s->pitch, d->pitch,
                   wb, h, 0, 0, 0, 0);
}

static enum PrismResult mm_line(struct PrismBoard *b, const struct PrismSurface *d,
                                WORD x, WORD y, WORD dx, WORD dy, ULONG colour)
{
    struct MinimigPriv *p = b->priv;
    ULONG dst;
    if (!(p->bltCaps & BLT_CAP_LINE) || !mm_storage(b, d) ||
        !d->bpp || d->bpp > 4 ||
        dx < -4095 || dx > 4095 || dy < -4095 || dy > 4095 ||
        (dy && !d->pitch))
        return PR_DECLINED;
    dst = d->offset + (ULONG)y * d->pitch + (ULONG)x * d->bpp;
    return mm_blit(b, BC_LINE, d->bpp - 1, 0, dst, 0, d->pitch, 0, 0,
                   colour, 0, (UWORD)dx, (UWORD)dy);
}

static enum PrismResult mm_expand(struct PrismBoard *b, const struct PrismSurface *d,
                                  UWORD x, UWORD y, UWORD w, UWORD h,
                                  const UBYTE *src, ULONG mod,
                                  ULONG fg, ULONG bg, BOOL transparent)
{
    struct MinimigPriv *p = b->priv;
    ULONG dst, stage = b->vramSize, rb = ((ULONG)w + 7) >> 3;
    UWORD tile, rows, row, done = 0, flags;
    enum PrismResult r;
    volatile UBYTE *out = b->vram + stage;
    if (!(p->bltCaps & BLT_CAP_TEMPLATE) || !mm_storage(b, d) ||
        !src || !w || !h || !rb || !d->bpp || d->bpp > 4 ||
        rb > MM_STAGE_SIZE || rb > p->bltMaxW ||
        (ULONG)w * d->bpp > p->bltMaxW)
        return PR_DECLINED;
    flags = d->bpp - 1;
    tile = MM_STAGE_SIZE / rb;
    if (tile > p->bltMaxH) tile = p->bltMaxH;
    if (!tile) return PR_DECLINED;
    if (transparent) flags |= BF_TRANSPARENT;
    while (done < h) {
        rows = h - done;
        if (rows > tile) rows = tile;
        if (mod == rb) {
            CopyMem((APTR)(src + (ULONG)done * mod), (APTR)out, (ULONG)rows * rb);
        } else {
            for (row = 0; row < rows; row++)
                CopyMem((APTR)(src + (ULONG)(done + row) * mod),
                        (APTR)(out + (ULONG)row * rb), rb);
        }
        dst = d->offset + (ULONG)(y + done) * d->pitch + (ULONG)x * d->bpp;
        r = mm_blit(b, BC_TEMPLATE, flags, stage, dst, rb, d->pitch,
                    w, rows, fg, bg, 0, 0);
        if (r != PR_DONE) return r;
        done += rows;
    }
    return PR_DONE;
}

static void mm_palette_bytes(const struct PrismPlanar *s,
                             const struct PrismSurface *d, volatile UBYTE *pal,
                             UWORD n)
{
    volatile ULONG *out = (volatile ULONG *)pal;
    UBYTE r, g, blue;
    UWORD i;
    ULONG rgb, v;
    UWORD v16;
    for (i = 0; i < n; i++) {
        rgb = s->colours ? s->colours[i] : (ULONG)i * 0x010101UL;
        r = (UBYTE)(rgb >> 16);
        g = (UBYTE)(rgb >> 8);
        blue = (UBYTE)rgb;
        v = 0;
        switch (d->format) {
        case PF_RGB555LE:
            if (s->pens16) {
                v16 = s->pens16[i];
            } else {
                v16 = (UWORD)(((r >> 3) << 10) | ((g >> 3) << 5) | (blue >> 3));
                v16 = (UWORD)((v16 << 8) | (v16 >> 8));
            }
            v = (ULONG)v16;
            break;
        case PF_RGB565LE:
            if (s->pens16) {
                v16 = s->pens16[i];
            } else {
                v16 = (UWORD)(((r >> 3) << 11) | ((g >> 2) << 5) | (blue >> 3));
                v16 = (UWORD)((v16 << 8) | (v16 >> 8));
            }
            v = (ULONG)v16;
            break;
        case PF_BGR24:
            v = ((ULONG)blue << 16) | ((ULONG)g << 8) | r;
            break;
        case PF_BGRA32:
            v = ((ULONG)blue << 24) | ((ULONG)g << 16) | ((ULONG)r << 8);
            break;
        }
        out[i] = v;
    }
}

static enum PrismResult mm_planar(struct PrismBoard *b, const struct PrismPlanar *s,
                                  const struct PrismSurface *d,
                                  UWORD sx, UWORD sy, UWORD dx, UWORD dy,
                                  UWORD w, UWORD h, UBYTE minterm, UBYTE mask)
{
    struct MinimigPriv *p = b->priv;
    const struct BitMap *bm = s->bitmap;
    ULONG stage = b->vramSize, pal_size = d->bpp == 1 ? 0 : 1024;
    ULONG rb = ((ULONG)w + 7) >> 3, plane_size, bx0;
    UWORD depth = bm->Depth, tile, rows, row, plane, done = 0, n;
    UBYTE shift, rshift, tail_mask;
    BOOL tail_next;
    UBYTE *buf = p->stageBuf;
    enum PrismResult r;
    if (!(p->bltCaps & BLT_CAP_PLANAR) || !buf || !mm_storage(b, d) ||
        !depth || depth > 8 || (minterm & 0xf0) != 0xc0 || mask != 0xff ||
        !w || w > MM_BLT_MAX_PLANAR_W || !rb || !h ||
        rb + 7 > p->bltMaxW || !d->bpp || d->bpp > 4)
        return PR_DECLINED;
    bx0 = sx >> 3;
    n = depth == 8 ? 256 : (UWORD)(1 << depth);
    shift = sx & 7;
    rshift = 8 - shift;
    tail_mask = (w & 7) ? (UBYTE)(0xff << (8 - (w & 7))) : 0xff;
    tail_next = shift && ((((ULONG)sx + w - 1) >> 3) > bx0 + rb - 1);
    tile = (MM_STAGE_SIZE - pal_size) / (ULONG)depth / rb;
    if (tile > p->bltMaxH) tile = p->bltMaxH;
    if (!tile) return PR_DECLINED;
    if (pal_size)
        mm_palette_bytes(s, d, b->vram + stage, n);
    while (done < h) {
        rows = h - done;
        if (rows > tile) rows = tile;
        plane_size = rb * rows;
        for (plane = 0; plane < depth; plane++) {
            UBYTE *out = buf + (ULONG)plane * plane_size;
            const UBYTE *src_plane = bm->Planes[plane];
            if (!src_plane) {
                memset(out, 0, plane_size);
                continue;
            }
            if (src_plane == (const UBYTE *)-1) {
                memset(out, 0xff, plane_size);
            } else {
                const UBYTE *sp = src_plane + (ULONG)(sy + done) * bm->BytesPerRow + bx0;
                if (!shift) {
                    if (bm->BytesPerRow == rb) {
                        CopyMem((APTR)sp, out, plane_size);
                    } else {
                        for (row = 0; row < rows; row++, sp += bm->BytesPerRow, out += rb)
                            CopyMem((APTR)sp, out, rb);
                    }
                } else {
                    ULONG pair_end = tail_next ? rb : rb - 1;
                    for (row = 0; row < rows; row++, sp += bm->BytesPerRow, out += rb) {
                        ULONG k;
                        for (k = 0; k < pair_end; k++)
                            out[k] = (UBYTE)((sp[k] << shift) | (sp[k + 1] >> rshift));
                        if (!tail_next)
                            out[pair_end] = (UBYTE)(sp[pair_end] << shift);
                    }
                }
            }
            if (tail_mask != 0xff) {
                UBYTE *last = buf + (ULONG)plane * plane_size + rb - 1;
                for (row = 0; row < rows; row++, last += rb)
                    *last &= tail_mask;
            }
        }
        CopyMem(buf, b->vram + stage + pal_size, plane_size * depth);
        r = mm_blit(b, BC_PLANAR, d->bpp - 1, stage + pal_size,
                    d->offset + (ULONG)(dy + done) * d->pitch + (ULONG)dx * d->bpp,
                    rb, d->pitch, w, rows, 0, 0,
                    pal_size ? stage : 0, ((ULONG)depth << 8) | 0xff >> (8 - depth));
        if (r != PR_DONE) return r;
        done += rows;
    }
    return PR_DONE;
}

static const struct PrismOps mm_ops = {
    .fill = mm_fill, .copy = mm_copy, .expand = mm_expand,
    .line = mm_line, .planar = mm_planar
};

#ifdef MINIMIG_FAKE
/* what rtl/rtg_blit.v does, on the fake VRAM */
static void mm_fake_blit(struct MinimigPriv *p)
{
    ULONG src = R32(p, R_BLT_SRC) & 0x7fffff, dst = R32(p, R_BLT_DST) & 0x7fffff;
    ULONG ss = R16(p, R_BLT_SSTR) & 0x3fff, ds = R16(p, R_BLT_DSTR) & 0x3fff;
    ULONG arg0 = R32(p, R_BLT_ARG0), arg1 = R32(p, R_BLT_ARG1);
    ULONG aux0 = R32(p, R_BLT_AUX0), aux1 = R32(p, R_BLT_AUX1);
    UWORD flags = R16(p, R_BLT_FLAGS), w = R16(p, R_BLT_W);
    UWORD h = R16(p, R_BLT_H), op = R16(p, R_BLT_CMD), y, x;
    UBYTE bpp = (flags & 3) + 1, byte;
    if (op == BC_FILL || op == BC_COPY || op == BC_TEMPLATE) {
        for (y = 0; y < h; y++) {
            if (op == BC_COPY)
                memmove(p->fakeVram + dst, p->fakeVram + src, w);
            else if (op == BC_FILL)
                for (x = 0; x < w; x++)
                    p->fakeVram[dst + x] =
                        (UBYTE)(arg0 >> (8 * (3 - (x & 3))));
            else {
                UBYTE *mask = p->fakeVram + src;
                UBYTE *out = p->fakeVram + dst;
                for (x = 0; x < w; x++) {
                    BOOL set = (mask[x >> 3] & (0x80 >> (x & 7))) != 0;
                    ULONG colour = set ? arg0 : arg1;
                    if (set || !(flags & BF_TRANSPARENT))
                        for (byte = 0; byte < bpp; byte++)
                            out[(ULONG)x * bpp + byte] =
                                (UBYTE)(colour >> (8 * (bpp - byte - 1)));
                }
            }
            src = flags & BF_REVERSE ? src - ss : src + ss;
            dst = flags & BF_REVERSE ? dst - ds : dst + ds;
        }
    }
    if (op == BC_LINE) {
        WORD dx = (WORD)aux0, dy = (WORD)aux1;
        UWORD ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
        UWORD length = ax >= ay ? ax : ay, minor = ax >= ay ? ay : ax;
        WORD ex = 0, ey = 0, sx = dx < 0 ? -1 : 1, sy = dy < 0 ? -1 : 1;
        UWORD error = length >> 1;
        for (x = 0; x <= length; x++) {
            UBYTE *out = p->fakeVram + dst + (ULONG)ey * ds + (ULONG)ex * bpp;
            UBYTE n;
            for (n = 0; n < bpp; n++)
                out[n] = (UBYTE)(arg0 >> (8 * (bpp - n - 1)));
            error += minor;
            if (ax >= ay) ex += sx; else ey += sy;
            if (error >= length) {
                error -= length;
                if (ax >= ay) ey += sy; else ex += sx;
            }
        }
    } else if (op == BC_PLANAR) {
        UWORD depth = aux1 >> 8, rb = (w + 7) >> 3;
        ULONG plane_size = rb * h;
        UBYTE plane;
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                UBYTE pen = 0;
                for (plane = 0; plane < depth; plane++)
                    if (p->fakeVram[src + (ULONG)plane * plane_size + y * rb + (x >> 3)] &
                        (0x80 >> (x & 7)))
                        pen |= 1 << plane;
                if (bpp == 1)
                    p->fakeVram[dst + (ULONG)y * ds + x] = pen;
                else
                    memcpy(p->fakeVram + dst + (ULONG)y * ds + (ULONG)x * bpp,
                           p->fakeVram + aux0 + (ULONG)pen * 4 + (4 - bpp), bpp);
            }
    }
    W16(p, R_BLT_STAT, 2 | (op << 8));
}
#endif

/* ---- the probe --------------------------------------------------------- */
#ifndef MINIMIG_FAKE
/* Older cores (every release before November 2026): fixed addresses, no
 * autoconfig node. $B80100 is read only on a machine that is a Minimig -
 * one of the core's own boards is there: its Zorro III fast RAM (0x139C),
 * its Zorro II fast RAM (2011/$51) or its Toccata (18260/12, absent only
 * in CDTV mode) - with a 68020 or better, as the P96 driver does it, and
 * must say $5001. A 68EC020 sees the registers too but not $02000000,
 * which it takes for chip RAM at 0: the exception vectors showing up there
 * say so. Under mmu.library (a 68060's) both windows are blank until
 * mm_mmu_map() maps them. */
static BOOL mm_legacy(void)
{
    const volatile ULONG *fb = (const volatile ULONG *)MM_LEGACY_VRAM;
    const volatile ULONG *chip = (const volatile ULONG *)0;
    UWORD i;
    if (!(SysBase->AttnFlags & AFF_68020))
        return FALSE;
    /* a core with the Zorro board (taken already, if driver_find passed
     * it by) has no fixed addresses to fall back on */
    if (FindConfigDev(NULL, MM_MFR, MM_PROD_RTG))
        return FALSE;
    if (!FindConfigDev(NULL, MM_MFR, (ULONG)-1) && !FindConfigDev(NULL, 2011, 0x51) &&
        !FindConfigDev(NULL, 18260, 12))
        return FALSE;
    mm_mmu_map(NULL);
    if (*(volatile UWORD *)(MM_LEGACY_REGS + R_ID) != MM_ID)
        return FALSE;
    for (i = 2; i < 64; i++)
        if (fb[i] != chip[i])
            return TRUE;
    return FALSE;
}
#endif

static BOOL mm_probe(struct PrismBoard *b)
{
    struct MinimigPriv *p = &priv;
#ifdef MINIMIG_FAKE
    if (!(p->fakeVram = AllocVec(MM_FAKE_SIZE, MEMF_ANY | MEMF_CLEAR)))
        return FALSE;
    memset(fakeRegs, 0, sizeof(fakeRegs));
    fakeRegs[R_ID / 2] = MM_ID;
    if (fakeBlitter) {
        fakeRegs[R_BLT_CAPS / 2] = 0x00ff;
        fakeRegs[R_BLT_VER / 2] = MM_BLT_VER;
        fakeRegs[R_BLT_MAXW / 2] = 16376;
        fakeRegs[R_BLT_MAXH / 2] = 4095;
    }
    p->regs      = (volatile UBYTE *)fakeRegs;
    b->name      = "Minimig RTG (fake)";
    b->configDev = NULL;
    b->vram      = p->fakeVram;
    b->vramSize  = MM_FAKE_SIZE;
#else
    struct ConfigDev *cd = driver_find(NULL, MM_MFR, MM_PROD_RTG);
    if (cd) {
        if (cd->cd_BoardSize < MM_REGS_OFF + 0x800)
            return FALSE;
        p->regs  = (volatile UBYTE *)cd->cd_BoardAddr + MM_REGS_OFF;
        b->vram  = (UBYTE *)cd->cd_BoardAddr;
        b->name  = "MiSTer Minimig RTG";
    } else if (mm_legacy()) {
        p->regs  = (volatile UBYTE *)MM_LEGACY_REGS;
        b->vram  = (UBYTE *)MM_LEGACY_VRAM;
        b->name  = "MiSTer Minimig RTG (fixed addresses)";
    } else
        return FALSE;
    if (R16(p, R_ID) != MM_ID)
        return FALSE;
    b->configDev = cd;
    b->vramSize  = MM_VRAM_SIZE;
#endif
    b->regs      = p->regs;
    /* one format per depth, the ones the core's P96 driver offers (known
     * to work) and 15-bit in the same byte order */
    b->formats   = PF_BIT(PF_CLUT8) | PF_BIT(PF_RGB565LE) | PF_BIT(PF_RGB555LE) |
                   PF_BIT(PF_BGR24) | PF_BIT(PF_BGRA32);
    if (R16(p, R_BLT_VER) == MM_BLT_VER) {
        p->bltCaps = R16(p, R_BLT_CAPS);
        p->bltMaxW = R16(p, R_BLT_MAXW);
        p->bltMaxH = R16(p, R_BLT_MAXH);
    } else
        p->bltCaps = p->bltMaxW = p->bltMaxH = 0;
    if (p->bltCaps)
        b->vramSize -= MM_STAGE_SIZE;
    if (p->bltCaps & BLT_CAP_PLANAR) {
        p->stageBuf = AllocVec(MM_STAGE_SIZE, MEMF_ANY);
        if (!p->stageBuf) {
            p->bltCaps &= ~BLT_CAP_PLANAR;
            puts("PrismD: Minimig planar blits on the CPU (no memory for staging buffer)");
        }
    } else
        p->stageBuf = NULL;
    b->flags     = (p->bltCaps & (BLT_CAP_FILL | BLT_CAP_LINE | BLT_CAP_TEMPLATE)) ?
                   PBF_BLIT_24 | PBF_BLIT_32 : 0;
    b->maxWidth  = MM_MAX_W;
    b->maxHeight = MM_MAX_H;
    b->priv      = p;
    p->format    = 0;
    p->down      = FALSE;
    p->addrHi    = R16(p, R_ADDR_HI);

    b->setMode         = mm_SetMode;
    b->checkMode       = mm_CheckMode;
    b->bytesPerRow     = mm_bpr;
    b->setDisplayStart = mm_SetDisplayStart;
    b->setPalette      = mm_SetPalette;
    b->setSwitch       = mm_SetSwitch;
    b->shutdown        = mm_Shutdown;
    b->ops = p->bltCaps ? &mm_ops : NULL;
    return TRUE;
}

#ifdef PRISM_DRIVER_MODULE
BOOL driver_probe(struct PrismBoard *b, const struct PrismDriverConfig *config)
{
    (void)config;
    return mm_probe(b);
}

/* Fast-RAM staging and the fake frame buffer go back when the driver ends,
 * shut down or not. */
void driver_retain(void)
{
    struct MinimigPriv *p = &priv;
    if (p->stageBuf) {
        FreeVec(p->stageBuf);
        p->stageBuf = NULL;
    }
#ifdef MINIMIG_FAKE
    if (p->fakeVram) {
        FreeVec(p->fakeVram);
        p->fakeVram = NULL;
    }
#endif
}
#endif
