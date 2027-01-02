/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2027 Laine Jones */
/*
 * drv_warp.c - the RTG display of the CS-Lab Warp accelerators (Warp1260,
 * Warp1240, Warp560), driven natively. BOARD=WARP, or Auto.
 *
 * NOT YET RUN ON A CARD: no emulator has this board, so until somebody
 * with a Warp reports, everything here is checked against the register
 * values only (tests/warp_modes.c).
 *
 * Where the register knowledge comes from (docs/warp-hw.md has it all):
 *   - Carlos Milan Figueredo's NetBSD driver, BSD 2-clause
 *     (https://github.com/cmilanf/netbsd-amiga-warpgfx): the boards, the
 *     timing and clock registers, both ways of setting the pixel clock and
 *     the PLL records (src/warp_pll.h, with his notice)
 *   - what CS-Lab's own Picasso96 driver was seen to write (csgfx.card
 *     22.96 and 30.76): the display start, the 8-bit and 32-bit modes, the
 *     doubled modes, the palette, the sprite, the blitter commands and the
 *     way back to the Amiga's picture. Facts only, no code taken over.
 *
 * The hardware:
 *   - two Zorro III boards of manufacturer 5120: product 100 is the frame
 *     buffer (a 32 MB window, 24 MB of it usable), 101 the registers
 *     (32-bit, big-endian)
 *   - a fixed set of display timings; the pixel clock is one of six fixed
 *     slots (firmware before 3076) or the FPGA's PLL, programmed register
 *     by register (3076 and later)
 *   - 8-bit with a palette, 16-bit R5G6B5 and 32-bit B,G,R,A, rows of
 *     whole 16 bytes; the display start counts in 16 bytes as well
 *   - small modes are shown doubled in the timing of the mode twice their
 *     size
 *   - a blitter that fills and copies rectangles at all three depths
 *   - a 16x48 sprite in three colours
 *   - with the RTG picture off, the board shows the Amiga's own picture
 *     in a 1280x1024 frame (1920x1080 when its firmware is set so)
 *
 * Built with -DWARP_FAKE the registers are an array in RAM: the host test
 * (tests/warp_modes.c) runs the driver that way.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <libraries/configvars.h>
#include <proto/exec.h>
#include <proto/expansion.h>
#include <stdio.h>
#include <string.h>
#include "boardops.h"
#include "warp_pll.h"
#ifdef PRISM_DRIVER_MODULE
#include "driver_module.h"
#endif

#define WARP_MFR        0x1400      /* 5120, CS-Lab                       */
#define WARP_PROD_FB    100
#define WARP_PROD_REG   101
#define WARP_VRAM       0x01800000UL /* what csgfx.card uses of the window */
#define WARP_REG_SIZE   0x00010000UL

/* registers, offsets into board 101 */
#define R_START         0x000       /* display start, in 16 bytes          */
#define R_FORMAT        0x004       /* pitch << 22 | height/2 << 11 | row, both in 16 bytes */
#define R_BLT_SRC       0x008       /* address of the first source pixel  */
#define R_BLT_DST       0x00c
#define R_BLT_SRCXY     0x010       /* y << 16 | x                         */
#define R_BLT_DSTXY     0x014
#define R_BLT_SIZE      0x018       /* h << 16 | w                         */
#define R_BLT_COLOUR    0x01c
#define R_BLT_CMD       0x020
#define R_BLT_STATUS    0x024
#define R_BLT_SRCPITCH  0x028       /* bytes                               */
#define R_BLT_DSTPITCH  0x02c
#define R_AUX           0x030       /* $2000 in a doubled mode             */
#define R_TIMING        0x100       /* seven longs, see timings[]          */
#define R_MODE          0x11c
#define R_SPRITE_X      0x120
#define R_SPRITE_Y      0x124
#define R_SCALE         0x128       /* bit 0 sprite on, 1 sprite 32 wide, 2-5 doubling */
#define R_SPRITE_RGB    0x12c       /* three longs, 0x00RRGGBB             */
#define R_CLK_STATUS    0x200
#define R_CLK_CTRL      0x204
#define R_INT_STATUS    0x208       /* bit 1: in the vertical sync         */
#define R_INT_CTRL      0x20c       /* 3 = interrupt on, 2 = off           */
#define R_DRP_ADDR      0x210
#define R_DRP_DATA      0x214
#define R_PASSTHROUGH   0x218       /* read only (3076): the native frame  */
#define R_PALETTE       0x800       /* 256 longs, 0x00RRGGBB               */
#define R_SPRITE_DATA   0xc00       /* the image, a long at a time         */
#define R_SPRITE_RESET  0xc04       /* back to its first long              */
#define R_FIRMWARE      0x5000

#define MODE_RTG        0x80        /* the frame buffer, not the Amiga     */
#define MODE_DOUBLED    0x40
#define MODE_32         0x10
#define MODE_16         0x08
#define MODE_COMMIT     0x04        /* written set, then clear             */
#define SCALE_SPRITE    0x01
#define SCALE_SPRITE32  0x02
#define SCALE_MASK      0x3c
#define SCALE_DOUBLED   0x14        /* x and y once                        */
#define AUX_DOUBLED     0x2000
#define CLK_READY       0x02
#define CLK_DRP_ERROR   0x01
#define CLK_DRP_PRESENT 0x04
#define CLK_PLL_RESET   0x08
#define CLK_SLOT_MASK   0x07
#define CLK_SLOT_SET    0x10
#define FIRMWARE_DRP    0x01234569UL
#define BLT_BUSY        0x19
#define INT_OFF         2
#define VSYNC_NOW       0x02

#define BLT_POLLS       1000000UL
#define CLK_POLLS       1000000UL
#define CLK_SETTLE      1000UL
#define VSYNC_POLLS     300000UL

#define SPRITE_W        16
#define SPRITE_H        48
#define SPRITE_LONGS    3072        /* the whole image store               */

/* ---- pixel clocks ------------------------------------------------------ */
enum { CK_25, CK_40, CK_65, CK_74, CK_85, CK_108, CK_119, CK_148, CK_COUNT };
struct WarpDrp { UBYTE addr; UWORD keep, value; };
static const struct WarpDrp drp25[]  = { WARP_DRP_25175000 };
static const struct WarpDrp drp40[]  = { WARP_DRP_40000000 };
static const struct WarpDrp drp65[]  = { WARP_DRP_65000000 };
static const struct WarpDrp drp74[]  = { WARP_DRP_74250000 };
static const struct WarpDrp drp85[]  = { WARP_DRP_85500000 };
static const struct WarpDrp drp108[] = { WARP_DRP_108000000 };
static const struct WarpDrp drp119[] = { WARP_DRP_119000000 };
static const struct WarpDrp drp148[] = { WARP_DRP_148500000 };
static const struct {
    const struct WarpDrp *drp;      /* firmware 3076 and later             */
    BYTE slot;                      /* before: the fixed slot, -1 = none   */
} clocks[CK_COUNT] = {
    { drp25, 0 }, { drp40, 1 }, { drp65, 2 }, { drp74, 3 },
    { drp85, -1 }, { drp108, 4 }, { drp119, -1 }, { drp148, 5 },
};

/* ---- timings: registers $100-$118 as csgfx.card writes them ------------
 * active, active << 12 | total, sync start << 12 | sync end (horizontal,
 * then the same three vertical), vertical total << 12 | horizontal total */
enum { T_1280x1024, T_640x480, T_640x400, T_800x600, T_1024x768, T_1280x720,
       T_1920x1080, T_1680x1050, T_1360x768 };
static const ULONG timings[][7] = {
    { 0x500, 0x00500698, 0x005305a0, 0x400, 0x0040042a, 0x00401404, 0x0042a698 },
    { 0x280, 0x00280320, 0x002902f0, 0x1e0, 0x001e020d, 0x001ea1ec, 0x0020d320 },
    { 0x280, 0x00280320, 0x002902f0, 0x190, 0x001901c1, 0x0019c19e, 0x001c1320 },
    { 0x320, 0x00320420, 0x003483c8, 0x258, 0x00258274, 0x0025925d, 0x00274420 },
    { 0x400, 0x00400540, 0x004184a0, 0x300, 0x00300326, 0x00303309, 0x00326540 },
    { 0x500, 0x00500672, 0x0056e596, 0x2d0, 0x002d02ee, 0x002d52da, 0x002ee672 },
    { 0x780, 0x00780898, 0x007d8804, 0x438, 0x00438465, 0x0043c441, 0x00465898 },
    { 0x690, 0x00690730, 0x006c06e0, 0x41a, 0x0041a438, 0x0041d423, 0x00438730 },
    { 0x550, 0x00550700, 0x00590600, 0x300, 0x0030031b, 0x00303309, 0x0031b700 },
};

/* ---- the modes ------------------------------------------------------------
 * sync: bit 1 = negative horizontal, bit 0 = negative vertical. doubled:
 * shown at twice the size in the timing named. drp: only with the PLL
 * (firmware 3076), the clock has no fixed slot or csgfx.card 22.96 did
 * not have the mode. */
static const struct WarpMode {
    UWORD w, h;
    UBYTE timing, clock, sync, doubled, drp, hz;
} modes[] = {
    {  640,  480, T_640x480,   CK_25,  3, 0, 0, 60 },
    {  640,  400, T_640x400,   CK_25,  2, 0, 0, 70 },
    {  800,  600, T_800x600,   CK_40,  0, 0, 0, 60 },
    { 1024,  768, T_1024x768,  CK_65,  3, 0, 0, 60 },
    { 1280,  720, T_1280x720,  CK_74,  0, 0, 0, 60 },
    { 1280, 1024, T_1280x1024, CK_108, 0, 0, 0, 60 },
    { 1920, 1080, T_1920x1080, CK_148, 0, 0, 0, 60 },
    {  320,  240, T_640x480,   CK_25,  3, 1, 0, 60 },
    {  320,  200, T_640x400,   CK_25,  2, 1, 0, 70 },
    { 1680, 1050, T_1680x1050, CK_119, 1, 0, 1, 60 },
    { 1360,  768, T_1360x768,  CK_85,  0, 0, 1, 60 },
    {  960,  540, T_1920x1080, CK_148, 0, 1, 1, 60 },
};
#define NMODES (sizeof(modes) / sizeof(modes[0]))
/* the frame the Amiga's own picture is shown in */
static const struct WarpMode native1024 = { 1280, 1024, T_1280x1024, CK_108, 0, 0, 0, 60 };
static const struct WarpMode native1080 = { 1920, 1080, T_1920x1080, CK_148, 0, 0, 0, 60 };

struct WarpPriv {
    volatile ULONG *regs;
    const struct WarpMode *mode;    /* the RTG mode, NULL before the first */
    ULONG bytesPerRow;              /* of the bitmap on display            */
    ULONG start;                    /* VRAM offset on display              */
    ULONG firmware;
    UBYTE format;                   /* enum PrismFormat of the mode        */
    UBYTE drp;                      /* the clock is set through the PLL    */
    UBYTE native;                   /* the Amiga's picture is shown        */
    UBYTE cleared;                  /* the sprite store was cleared        */
    UBYTE noVsync;                  /* the sync flag did not move: no waiting */
    UBYTE shift;                    /* 1 in a doubled mode (sprite steps)  */
};
static struct WarpPriv priv;

#ifdef WARP_FAKE
static ULONG fakeRegs[0x6000 / 4];
#endif

#define RD(p, off)      ((p)->regs[(off) / 4])
#define WR(p, off, v)   ((p)->regs[(off) / 4] = (ULONG)(v))
/* csgfx.card 30.76 puts a NOP (the 68040 and 68060 then finish their
 * pending writes) before it polls the blitter or reads a PLL register */
#define SYNC()          __asm__ volatile("nop" ::: "memory")

static UBYTE warp_shift(UBYTE pf)          /* bytes per pixel as a shift; 0xff = not ours */
{
    switch (pf) {
    case PF_CLUT8:    return 0;
    case PF_RGB565BE: return 1;
    case PF_BGRA32:   return 2;
    }
    return 0xff;
}

static const struct WarpMode *warp_find(const struct WarpPriv *p, UWORD w, UWORD h)
{
    UWORD i;
    for (i = 0; i < NMODES; i++)
        if (modes[i].w == w && modes[i].h == h)
            return modes[i].drp && !p->drp ? NULL : &modes[i];
    return NULL;
}

/* rows of whole 16 bytes: what the display and the blitter count in */
static ULONG warp_bpr(struct PrismBoard *b, UWORD w, UWORD h, UBYTE bpp)
{
    (void)b; (void)h;
    return ((ULONG)w * bpp + 15) & ~15UL;
}

/* ---- the pixel clock ----------------------------------------------------- */
static BOOL clk_ready(struct WarpPriv *p)
{
    ULONG n;
    for (n = 0; n < CLK_POLLS; n++)
        if (RD(p, R_CLK_STATUS) & CLK_READY)
            return TRUE;
    return FALSE;
}

/* firmware before 3076: one of six fixed clocks */
static BOOL clk_slot(struct WarpPriv *p, UBYTE clock)
{
    BYTE slot = clocks[clock].slot;
    ULONG n;
    if (slot < 0)
        return FALSE;
    if ((RD(p, R_CLK_CTRL) & CLK_SLOT_MASK) == (ULONG)slot && (RD(p, R_CLK_STATUS) & CLK_READY))
        return TRUE;
    WR(p, R_CLK_CTRL, CLK_SLOT_SET | slot);
    /* let the old clock's ready flag drop before waiting for the new one's */
    for (n = 0; n < CLK_SETTLE && (RD(p, R_CLK_STATUS) & CLK_READY); n++)
        ;
    return clk_ready(p);
}

static BOOL drp_read(struct WarpPriv *p, UBYTE addr, UWORD *v)
{
    ULONG d;
    WR(p, R_DRP_ADDR, addr & 0x7f);
    SYNC();
    d = RD(p, R_DRP_DATA);
    if (RD(p, R_CLK_STATUS) & CLK_DRP_ERROR)
        return FALSE;
    *v = (UWORD)d;
    return TRUE;
}

/* firmware 3076 and later: the PLL's registers, as csgfx.card 30.76 sets
 * them - held in reset, each record read, changed and written back,
 * released, then the wait for lock. Nothing is written when the PLL
 * already holds the clock. */
static BOOL clk_drp(struct WarpPriv *p, UBYTE clock)
{
    const struct WarpDrp *r = clocks[clock].drp;
    UWORD i, v = 0;
    BOOL ok = TRUE;

    if (!(RD(p, R_CLK_CTRL) & CLK_PLL_RESET) && (RD(p, R_CLK_STATUS) & CLK_READY)) {
        for (i = 0; i < WARP_DRP_RECORDS; i++)
            if (!drp_read(p, r[i].addr, &v) || (UWORD)(v & ~r[i].keep) != r[i].value)
                break;
        if (i == WARP_DRP_RECORDS)
            return TRUE;
    }
    WR(p, R_CLK_CTRL, RD(p, R_CLK_CTRL) | CLK_PLL_RESET);
    for (i = 0; i < WARP_DRP_RECORDS && ok; i++) {
        if (!(ok = drp_read(p, r[i].addr, &v)))
            break;
        WR(p, R_DRP_DATA, (v & r[i].keep) | r[i].value);    /* the address stays selected */
        SYNC();
        if (RD(p, R_CLK_STATUS) & CLK_DRP_ERROR)
            ok = FALSE;
    }
    WR(p, R_CLK_CTRL, RD(p, R_CLK_CTRL) & ~CLK_PLL_RESET);
    return ok && clk_ready(p);
}

static BOOL warp_clock(struct WarpPriv *p, UBYTE clock)
{
    return p->drp ? clk_drp(p, clock) : clk_slot(p, clock);
}

/* ---- modes ------------------------------------------------------------------ */
static BOOL warp_CheckMode(struct PrismBoard *b, struct PrismMode *m)
{
    struct WarpPriv *p = b->priv;
    const struct WarpMode *wm;
    UBYTE s = warp_shift(m->format);
    if (s == 0xff || !(b->formats & PF_BIT(m->format)))
        return FALSE;
    if (!(wm = warp_find(p, m->width, m->height)))
        return FALSE;
    if (m->refresh && m->refresh != wm->hz)
        return FALSE;
    /* no oversized (autoscroll) screens yet: the display start moves in
     * steps of 16 bytes, which is 16, 8 or 4 pixels */
    if (m->pitchPixels && m->pitchPixels != m->width)
        return FALSE;
    m->bytesPerRow = warp_bpr(b, m->width, m->height, 1 << s);
    return m->bytesPerRow * m->height <= b->vramSize;
}

/* The mode registers in csgfx.card's order, then the commit pulse. rtg:
 * the frame buffer is shown (FALSE: the Amiga's picture in this frame).
 * pitch is the row length of the bitmap on display, in bytes. */
static void warp_program(struct WarpPriv *p, const struct WarpMode *wm, UBYTE s, ULONG pitch, BOOL rtg)
{
    const ULONG *t = timings[wm->timing];
    ULONG row = ((ULONG)wm->w >> 4) << s;       /* the displayed bytes of a row / 16 */
    ULONG v;
    UWORD i;

    Forbid();                                   /* the sprite bits live in this register too */
    WR(p, R_SCALE, (RD(p, R_SCALE) & ~SCALE_MASK) | (wm->doubled ? SCALE_DOUBLED : 0));
    Permit();
    WR(p, R_AUX, wm->doubled ? AUX_DOUBLED : 0);
    WR(p, R_FORMAT, ((pitch >> 4) << 22) | ((ULONG)(wm->h >> 1) << 11) | row);
    for (i = 0; i < 7; i++)
        WR(p, R_TIMING + 4 * i, t[i]);
    v = (rtg ? MODE_RTG : 0) | (s == 1 ? MODE_16 : s == 2 ? MODE_32 : 0) |
        (wm->doubled ? MODE_DOUBLED : 0) | wm->sync;
    WR(p, R_MODE, v | MODE_COMMIT);
    WR(p, R_MODE, v);
}

static void warp_SetDisplayStart(struct PrismBoard *b, ULONG off)
{
    struct WarpPriv *p = b->priv;
    p->start = off;
    if (p->mode && !p->native)
        WR(p, R_START, off >> 4);
}

/* clock, mode and display start of the RTG mode in priv */
static BOOL warp_show(struct PrismBoard *b)
{
    struct WarpPriv *p = b->priv;
    const struct WarpMode *wm = p->mode;
    UWORD i;

    WR(p, R_INT_CTRL, INT_OFF);                 /* no handler of ours: keep INT2 quiet */
    if (!p->cleared) {                          /* as csgfx.card does once: an empty sprite */
        WR(p, R_SPRITE_RESET, 0);
        for (i = 0; i < SPRITE_LONGS; i++)
            WR(p, R_SPRITE_DATA, 0);
        p->cleared = TRUE;
    }
    if (!warp_clock(p, wm->clock)) {
        printf("PrismD: Warp: the pixel clock for %ux%u did not lock (status $%08lx, control $%08lx)\n",
               wm->w, wm->h, (unsigned long)RD(p, R_CLK_STATUS), (unsigned long)RD(p, R_CLK_CTRL));
        return FALSE;
    }
    p->shift = wm->doubled ? 1 : 0;
    p->native = FALSE;
    WR(p, R_START, p->start >> 4);
    warp_program(p, wm, warp_shift(p->format), p->bytesPerRow, TRUE);
    return TRUE;
}

static BOOL warp_SetMode(struct PrismBoard *b, struct PrismMode *m)
{
    struct WarpPriv *p = b->priv;
    const struct WarpMode *was = p->mode;
    if (!warp_CheckMode(b, m))
        return FALSE;
    p->mode = warp_find(p, m->width, m->height);
    p->format = m->format;
    p->bytesPerRow = m->bytesPerRow;
    if (!warp_show(b)) {
        p->mode = was;
        return FALSE;
    }
    printf("PrismD: Warp %ux%u, %u bytes per pixel, %s clock\n", m->width, m->height,
           1U << warp_shift(m->format), p->drp ? "PLL" : "fixed");
    return TRUE;
}

/* The Amiga's own picture: the board shows it in a 1280x1024 frame at
 * 108 MHz; firmware 3076 can be set to a 1920x1080 frame instead and says
 * so in $218 (its top byte 1 and bit 0). csgfx.card programs that frame in
 * its 32-bit layout with the frame buffer bit clear. */
static void warp_native(struct PrismBoard *b)
{
    struct WarpPriv *p = b->priv;
    const struct WarpMode *wm = &native1024;
    ULONG v;
    WR(p, R_INT_CTRL, INT_OFF);
    if (p->native)
        return;
    if (p->drp && (v = RD(p, R_PASSTHROUGH), (v >> 24) == 1 && (v & 1)))
        wm = &native1080;
    p->native = TRUE;
    warp_clock(p, wm->clock);
    warp_program(p, wm, 2, (ULONG)wm->w * 4, FALSE);
    WR(p, R_MODE, RD(p, R_MODE) & ~MODE_RTG);
}

static void warp_SetSwitch(struct PrismBoard *b, BOOL rtg)
{
    struct WarpPriv *p = b->priv;
    if (!rtg)
        warp_native(b);
    else if (p->native && p->mode)
        warp_show(b);
}

static void warp_SetPalette(struct PrismBoard *b, UWORD first, UWORD count, const UBYTE *rgb)
{
    struct WarpPriv *p = b->priv;
    UWORD i;
    for (i = 0; i < count && first + i < 256; i++, rgb += 3)
        WR(p, R_PALETTE + 4 * (first + i), ((ULONG)rgb[0] << 16) | ((ULONG)rgb[1] << 8) | rgb[2]);
}

/* The status register says when the display is in its vertical sync: out
 * of the one we may be in, then into the next. Bounded; a flag that never
 * moves (csgfx.card only trusts it with its interrupt on) ends the waiting
 * for good. */
static void warp_WaitVBlank(struct PrismBoard *b)
{
    struct WarpPriv *p = b->priv;
    ULONG n = 0;
    if (p->noVsync || p->native || !p->mode)
        return;
    while ((RD(p, R_INT_STATUS) & VSYNC_NOW) && n < VSYNC_POLLS)
        n++;
    while (!(RD(p, R_INT_STATUS) & VSYNC_NOW) && n < VSYNC_POLLS)
        n++;
    if (n >= VSYNC_POLLS)
        p->noVsync = TRUE;
}

static void warp_CursorShow(struct PrismBoard *b, BOOL on);
static void warp_Shutdown(struct PrismBoard *b)
{
    warp_CursorShow(b, FALSE);
    warp_native(b);
}

/* ---- the blitter -------------------------------------------------------------
 * Fill and copy at all three depths. The address registers take the 68k
 * address of the first pixel, the pitch registers bytes; the x and y of
 * the rectangle go in as well (csgfx.card writes both). Overlapping copies
 * inside a bitmap are the board's own business: csgfx.card sends them the
 * same way whatever the direction. */
static BOOL blt_wait(struct WarpPriv *p)
{
    ULONG n;
    SYNC();
    for (n = 0; n < BLT_POLLS; n++)
        if (!(RD(p, R_BLT_STATUS) & BLT_BUSY))
            return TRUE;
    return FALSE;
}

static void warp_WaitBlit(struct PrismBoard *b)
{
    blt_wait(b->priv);
}

static BOOL warp_surface(struct PrismBoard *b, const struct PrismSurface *s)
{
    return (s->flags & PSF_VRAM) && warp_shift(s->format) != 0xff &&
           s->pitch && s->pitch <= 0xffff && s->offset <= b->vramSize &&
           s->allocation <= b->vramSize - s->offset;
}

static enum PrismResult warp_fill(struct PrismBoard *b, const struct PrismSurface *d,
                                  UWORD x, UWORD y, UWORD w, UWORD h, ULONG colour)
{
    static const UBYTE cmd[] = { 2, 6, 10 };
    struct WarpPriv *p = b->priv;
    UBYTE s;
    if (!warp_surface(b, d) || !w || !h)
        return PR_DECLINED;
    s = warp_shift(d->format);
    if (!blt_wait(p))
        return PR_FAILED;
    WR(p, R_BLT_DSTPITCH, d->pitch);
    WR(p, R_BLT_DST, (ULONG)b->vram + d->offset + (ULONG)y * d->pitch + ((ULONG)x << s));
    WR(p, R_BLT_SIZE, ((ULONG)h << 16) | w);
    WR(p, R_BLT_DSTXY, ((ULONG)y << 16) | x);
    WR(p, R_BLT_COLOUR, colour);
    WR(p, R_BLT_CMD, cmd[s]);
    return blt_wait(p) ? PR_DONE : PR_FAILED;
}

static enum PrismResult warp_copy(struct PrismBoard *b, const struct PrismSurface *s,
                                  const struct PrismSurface *d, UWORD sx, UWORD sy,
                                  UWORD dx, UWORD dy, UWORD w, UWORD h)
{
    static const UBYTE cmd[] = { 1, 5, 9 };
    struct WarpPriv *p = b->priv;
    UBYTE sh;
    if (!warp_surface(b, s) || !warp_surface(b, d) || s->format != d->format)
        return PR_DECLINED;
    /* csgfx.card leaves rectangles one pixel wide or high to the CPU */
    if (w < 2 || h < 2)
        return PR_DECLINED;
    /* two bitmaps that share memory: not a case the board was seen to get */
    if (!(s->offset == d->offset && s->pitch == d->pitch) &&
        s->offset + s->allocation > d->offset && d->offset + d->allocation > s->offset)
        return PR_DECLINED;
    sh = warp_shift(d->format);
    if (!blt_wait(p))
        return PR_FAILED;
    WR(p, R_BLT_SRC, (ULONG)b->vram + s->offset + (ULONG)sy * s->pitch + ((ULONG)sx << sh));
    WR(p, R_BLT_DST, (ULONG)b->vram + d->offset + (ULONG)dy * d->pitch + ((ULONG)dx << sh));
    WR(p, R_BLT_SIZE, ((ULONG)h << 16) | w);
    WR(p, R_BLT_SRCXY, ((ULONG)sy << 16) | sx);
    WR(p, R_BLT_DSTXY, ((ULONG)dy << 16) | dx);
    WR(p, R_BLT_SRCPITCH, s->pitch);
    WR(p, R_BLT_DSTPITCH, d->pitch);
    WR(p, R_BLT_CMD, cmd[sh]);
    return blt_wait(p) ? PR_DONE : PR_FAILED;
}

static const struct PrismOps warp_ops = { .fill = warp_fill, .copy = warp_copy };

/* ---- the sprite: 16 pixels wide, 48 rows, three colours ----------------
 * A long per row, the leftmost pixel in bits 1-0: bit 0 of the pen in the
 * even bit, bit 1 in the odd one. In a doubled mode the position counts in
 * the doubled picture. */
static void warp_CursorImage(struct PrismBoard *b, const UBYTE *img, const UBYTE *rgb)
{
    struct WarpPriv *p = b->priv;
    UWORD x, y;
    Forbid();
    WR(p, R_SCALE, RD(p, R_SCALE) & ~SCALE_SPRITE32);
    Permit();
    WR(p, R_SPRITE_RESET, 0);
    for (y = 0; y < SPRITE_H; y++) {
        ULONG row = 0;
        for (x = 0; x < SPRITE_W; x++)
            row |= (ULONG)(img[y * CURSOR_SIZE + x] & 3) << (2 * x);
        WR(p, R_SPRITE_DATA, row);
    }
    for (x = 0; x < 3; x++, rgb += 3)
        WR(p, R_SPRITE_RGB + 4 * x, ((ULONG)rgb[0] << 16) | ((ULONG)rgb[1] << 8) | rgb[2]);
}

static void warp_CursorShow(struct PrismBoard *b, BOOL on)
{
    struct WarpPriv *p = b->priv;
    ULONG v;
    Forbid();
    v = RD(p, R_SCALE);
    WR(p, R_SCALE, on ? v | SCALE_SPRITE : v & ~SCALE_SPRITE);
    Permit();
}

static void warp_CursorMove(struct PrismBoard *b, WORD x, WORD y)
{
    struct WarpPriv *p = b->priv;
    WR(p, R_SPRITE_X, (ULONG)(UWORD)x << p->shift);
    WR(p, R_SPRITE_Y, (ULONG)(UWORD)y << p->shift);
}

/* ---- the probe ------------------------------------------------------------- */
static BOOL warp_probe(struct PrismBoard *b)
{
    struct WarpPriv *p = &priv;
    ULONG status;
#ifdef WARP_FAKE
    /* the driver itself never reads or writes the frame buffer: the fake
     * one is an address only */
    p->regs      = fakeRegs;
    b->configDev = NULL;
    b->vram      = (UBYTE *)0x50000000UL;
    b->vramSize  = 4UL << 20;
#else
    struct ConfigDev *fb = driver_find(NULL, WARP_MFR, WARP_PROD_FB);
    struct ConfigDev *rg = driver_find(NULL, WARP_MFR, WARP_PROD_REG);
    if (!fb || !rg || rg->cd_BoardSize < WARP_REG_SIZE)
        return FALSE;
    p->regs      = (volatile ULONG *)rg->cd_BoardAddr;
    b->configDev = fb;
    b->vram      = (UBYTE *)fb->cd_BoardAddr;
    b->vramSize  = fb->cd_BoardSize < WARP_VRAM ? fb->cd_BoardSize : WARP_VRAM;
#endif
    /* which way the clock is set: csgfx.card 30.76 takes the PLL only with
     * this firmware word and the PLL's flag in the clock status */
    p->firmware = RD(p, R_FIRMWARE);
    status = RD(p, R_CLK_STATUS);
    p->drp = p->firmware >= FIRMWARE_DRP && p->firmware != 0xffffffffUL &&
             status != 0xffffffffUL && (status & CLK_DRP_PRESENT);
    p->mode = NULL;
    p->native = FALSE;
    p->cleared = FALSE;
    p->noVsync = FALSE;

    b->name      = "Warp RTG";
    b->regs      = (volatile UBYTE *)p->regs;
    b->formats   = PF_BIT(PF_CLUT8) | PF_BIT(PF_RGB565BE) | PF_BIT(PF_BGRA32);
    b->flags     = PBF_HW_CURSOR | PBF_BLIT_32;
    b->maxWidth  = 1920;
    b->maxHeight = 1080;
    b->priv      = p;
    b->cursorW   = SPRITE_W;
    b->cursorH   = SPRITE_H;

    b->setMode         = warp_SetMode;
    b->checkMode       = warp_CheckMode;
    b->bytesPerRow     = warp_bpr;
    b->setDisplayStart = warp_SetDisplayStart;
    b->setPalette      = warp_SetPalette;
    b->setSwitch       = warp_SetSwitch;
    b->waitVBlank      = warp_WaitVBlank;
    b->shutdown        = warp_Shutdown;
    b->waitBlit        = warp_WaitBlit;
    b->ops             = &warp_ops;
    b->cursorImage     = warp_CursorImage;
    b->cursorShow      = warp_CursorShow;
    b->cursorMove      = warp_CursorMove;
    printf("PrismD: Warp RTG: frame buffer $%08lx, %lu MB, registers $%08lx, firmware word $%08lx, %s clock\n",
           (unsigned long)b->vram, (unsigned long)(b->vramSize >> 20), (unsigned long)p->regs,
           (unsigned long)p->firmware, p->drp ? "PLL" : "fixed");
    return TRUE;
}

#ifdef PRISM_DRIVER_MODULE
BOOL driver_probe(struct PrismBoard *b, const struct PrismDriverConfig *config)
{
    (void)config;
    return warp_probe(b);
}

void driver_retain(void)
{
}
#endif
