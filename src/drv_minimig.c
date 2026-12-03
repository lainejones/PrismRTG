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
 *   - on newer cores a blitter that fills and copies rectangles of bytes
 *     in VRAM (BLT_CAPS reads $B117); older ones have none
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

/* the blitter (docs/minimig-hw.md 4): addresses are VRAM offsets, sizes
 * in bytes; a start is ignored while one runs */
#define R_BLT_SRC   0x10        /* 22:0 */
#define R_BLT_DST   0x14        /* 22:0 */
#define R_BLT_SSTR  0x18        /* 13:0 */
#define R_BLT_DSTR  0x1A        /* 13:0 */
#define R_BLT_W     0x1C        /* 13:0, bytes per row */
#define R_BLT_H     0x1E        /* 11:0, rows */
#define R_BLT_PAT   0x20        /* fill pattern, bits 31-24 the first byte of a row */
#define R_BLT_CMD   0x24        /* write: start; read: bit 0 busy */
#define R_BLT_CAPS  0x26
#define BLT_FILL    0
#define BLT_COPY    1
#define BLT_REV     2           /* rows from the last one up */
#define BLT_ABORT   4           /* stop and quiesce the current job */
#define MM_BLT_ID   0xB117
#define MM_BLT_MAXW 16376       /* the line buffer */
#define MM_BLT_MAXH 4095
/* Smaller jobs decline: the CPU is done with them before the blitter has
 * been set up and the core's cache invalidated (which every blit does). */
#define MM_BLT_MIN  512
#define MM_BLT_SPIN 0x400000UL  /* busy polls before giving up (seconds) */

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
}

/* ---- the blitter ------------------------------------------------------- */
/* Runs one blit to the end. Before it starts the core writes out what the
 * CPU still has queued for DDR, and when it is done it invalidates the
 * core's copies of VRAM, so the CPU and the blitter see the same pixels. */
static enum PrismResult mm_blit(struct PrismBoard *b, ULONG src, ULONG dst, ULONG sstr,
                                ULONG dstr, ULONG wb, UWORD h, ULONG pat, UWORD cmd)
{
    struct MinimigPriv *p = b->priv;
    ULONG n = MM_BLT_SPIN;
    W32(p, R_BLT_SRC, src);
    W32(p, R_BLT_DST, dst);
    W16(p, R_BLT_SSTR, sstr);
    W16(p, R_BLT_DSTR, dstr);
    W16(p, R_BLT_W, wb);
    W16(p, R_BLT_H, h);
    if (!(cmd & BLT_COPY))
        W32(p, R_BLT_PAT, pat);
    W16(p, R_BLT_CMD, cmd);
#ifdef MINIMIG_FAKE
    if (fakeBlitter)
        mm_fake_blit(p);
#endif
    while (R16(p, R_BLT_CMD) & 1) {
        if (!--n) {
            W16(p, R_BLT_CMD, BLT_ABORT);
#ifdef MINIMIG_FAKE
            /* The fake register otherwise has no engine to answer the abort. */
            W16(p, R_BLT_CMD, 0);
#endif
            while (R16(p, R_BLT_CMD) & 1)
                ;
            return PR_FAILED;
        }
    }
    return PR_DONE;
}

static BOOL mm_storage(struct PrismBoard *b, const struct PrismSurface *s)
{
    return (s->flags & PSF_VRAM) && s->pitch <= MM_MAX_STRIDE &&
           s->offset <= b->vramSize && s->allocation <= b->vramSize - s->offset;
}

static BOOL mm_size(ULONG wb, UWORD h)
{
    return wb && h && wb <= MM_BLT_MAXW && h <= MM_BLT_MAXH && wb * h >= MM_BLT_MIN;
}

/* The pattern repeats every 4 bytes, so 8/16/32-bit pixels are one fill.
 * 24-bit: the CPU writes the first row and the blitter copies it to the
 * others (a source stride of 0). */
static enum PrismResult mm_fill(struct PrismBoard *b, const struct PrismSurface *d,
                                UWORD x, UWORD y, UWORD w, UWORD h, ULONG c)
{
    ULONG wb = (ULONG)w * d->bpp, dst, pat;
    if (!mm_storage(b, d) || !mm_size(wb, h))
        return PR_DECLINED;
    dst = d->offset + (ULONG)y * d->pitch + (ULONG)x * d->bpp;
    switch (d->bpp) {
    case 1: pat = (c & 0xff) * 0x01010101UL; break;
    case 2: pat = (c & 0xffff) * 0x00010001UL; break;
    case 4: pat = c; break;
    case 3: {
        volatile UBYTE *o = b->vram + dst;
        UWORD i;
        if (h < 2)
            return PR_DECLINED;
        for (i = 0; i < w; i++, o += 3) {
            o[0] = (UBYTE)(c >> 16);
            o[1] = (UBYTE)(c >> 8);
            o[2] = (UBYTE)c;
        }
        return mm_blit(b, dst, dst + d->pitch, 0, d->pitch, wb, h - 1, 0, BLT_COPY);
    }
    default:
        return PR_DECLINED;
    }
    return mm_blit(b, 0, dst, 0, d->pitch, wb, h, pat, BLT_FILL);
}

/* Byte copies, so any format. The blitter reads a whole row before it
 * writes it, so rows may overlap themselves; for overlapping rows it goes
 * from the last one up when the destination lies after the source. */
static enum PrismResult mm_copy(struct PrismBoard *b, const struct PrismSurface *s,
                                const struct PrismSurface *d, UWORD sx, UWORD sy,
                                UWORD dx, UWORD dy, UWORD w, UWORD h)
{
    ULONG wb = (ULONG)w * d->bpp, src, dst;
    UWORD cmd = BLT_COPY;
    if (!mm_storage(b, s) || !mm_storage(b, d) || s->bpp != d->bpp || !mm_size(wb, h))
        return PR_DECLINED;
    src = s->offset + (ULONG)sy * s->pitch + (ULONG)sx * s->bpp;
    dst = d->offset + (ULONG)dy * d->pitch + (ULONG)dx * d->bpp;
    if (s->offset == d->offset && s->pitch == d->pitch) {
        if (dst > src) {
            src += (ULONG)(h - 1) * s->pitch;
            dst += (ULONG)(h - 1) * d->pitch;
            cmd |= BLT_REV;
        }
    } else if (s->offset + s->allocation > d->offset && d->offset + d->allocation > s->offset)
        return PR_DECLINED;
    return mm_blit(b, src, dst, s->pitch, d->pitch, wb, h, 0, cmd);
}

static const struct PrismOps mm_ops = { .fill = mm_fill, .copy = mm_copy };

#ifdef MINIMIG_FAKE
/* what rtl/rtg_blit.v does, on the fake VRAM */
static void mm_fake_blit(struct MinimigPriv *p)
{
    ULONG src = R32(p, R_BLT_SRC) & 0x7fffff, dst = R32(p, R_BLT_DST) & 0x7fffff;
    ULONG ss = R16(p, R_BLT_SSTR) & 0x3fff, ds = R16(p, R_BLT_DSTR) & 0x3fff;
    ULONG w = R16(p, R_BLT_W) & 0x3fff, pat = R32(p, R_BLT_PAT);
    UWORD h = R16(p, R_BLT_H) & 0xfff, cmd = R16(p, R_BLT_CMD), y;
    ULONG x;
    for (y = 0; y < h; y++) {
        UBYTE *o = p->fakeVram + dst;
        if (cmd & BLT_COPY)
            memmove(o, p->fakeVram + src, w);
        else
            for (x = 0; x < w; x++)
                o[x] = (UBYTE)(pat >> (8 * (3 - (x & 3))));
        src = cmd & BLT_REV ? src - ss : src + ss;
        dst = cmd & BLT_REV ? dst - ds : dst + ds;
    }
    W16(p, R_BLT_CMD, 0);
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
    if (fakeBlitter)
        fakeRegs[R_BLT_CAPS / 2] = MM_BLT_ID;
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
    b->flags     = R16(p, R_BLT_CAPS) == MM_BLT_ID ?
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
    /* only fills and copies, through the operation table: it declines
     * what the CPU does faster (the direct hooks can't) */
    b->ops             = (b->flags & PBF_BLIT_32) ? &mm_ops : NULL;
    return TRUE;
}

#ifdef PRISM_DRIVER_MODULE
BOOL driver_probe(struct PrismBoard *b, const struct PrismDriverConfig *config)
{
    (void)config;
    return mm_probe(b);
}

/* The fake frame buffer is plain fast RAM no display reads: it goes back
 * when the driver ends, shut down or not. */
void driver_retain(void)
{
#ifdef MINIMIG_FAKE
    struct MinimigPriv *p = &priv;
    if (p->fakeVram) {
        FreeVec(p->fakeVram);
        p->fakeVram = NULL;
    }
#endif
}
#endif
