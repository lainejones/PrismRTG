/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones
 * Copyright (C) 2026 Stefan Reinauer */
/*
 * drv_zz9000.c - MNT ZZ9000 board driver.
 *
 * Written from docs/zz9000-hw.md, checked against the v2.8.1 driver and
 * firmware sources (ZZ9000.card 2.13). The firmware owns the video output:
 * a size it has a preset for is one write to MODE (0x02); any other size
 * (BlitterStudio firmware 2.8.0+, capability ZZ_FW_CAP_CUSTOM_MODE) is a
 * modeline Prism computes and stages through the custom-mode registers
 * (docs/zz9000-hw.md 2.6). The displayed framebuffer is set with the pan
 * registers, and native Amiga video is shown by pointing the pan at the
 * capture buffer and turning capture on.
 *
 * Every register is 16 bits wide. Addresses handed to the card are byte
 * offsets from VRAM = board + 0x10000. Zorro III boards take blitter-style
 * commands through a "GFXData" mailbox in card memory plus a DMA_OP write;
 * Zorro II boards use the register file.
 */
#include <exec/types.h>
#include <libraries/configvars.h>
#include <proto/exec.h>
#include <proto/expansion.h>
#include "boardops.h"
#include "div.h"
#include "mmulib.h"

extern struct ExpansionBase *ExpansionBase;

#define ZZ_MFR          0x6d6e
#define ZZ_PROD_Z2      3
#define ZZ_PROD_Z3      4

/* registers (offsets from the board base) */
#define REG_MODE        0x02
#define REG_PAN_HI      0x0a
#define REG_PAN_LO      0x0c
#define REG_X1          0x10
#define REG_Y1          0x12
#define REG_X2          0x14
#define REG_BLIT_SRC_HI 0x28          /* source offset (the split's bottom)  */
#define REG_BLIT_SRC_LO 0x2a
#define REG_SPLIT_POS   0x5e          /* trigger: the split line             */
#define REG_COLORMODE   0x30
#define REG_SPRITE_SHOW 0x48          /* 1 = cursor on, 2 = off              */
#define REG_VBLANK      0x4c
#define REG_USER1       0x40          /* the operand of SET_FEATURE         */
#define REG_DMA_OP      0x5a
#define REG_SET_FEATURE 0x60
#define FEATURE_DPMS    4             /* BlitterStudio firmware 2.7+         */
#define FEATURE_VIDEO_OVERLAY 3       /* firmware 2.8+: the overlay's master gate
                                       * (zz_regs.h CARD_FEATURE_VIDEO_OVERLAY) */
#define REG_FW_VERSION  0xc0
#define REG_FW_CAPS     0xe6
#define REG_CFG_KEY     0xe8          /* ZZ9000.CFG query (firmware 2.3+)    */
#define REG_CFG_PRESENT 0xea
#define REG_GAMMA       0x64          /* output gamma in hundredths          */
#define CFG_KEY_GAMMA_BOOT 40         /* the gamma an Amiga reset restores   */
#define REG_CX_DATA_HI  0x1000
#define REG_CX_DATA_LO  0x1002
#define REG_CX_OP       0x1004
#define REG_CAPTURE     0x1006

/* custom modeline registers (firmware 2.8.0+): zz_custom_mode.h in
 * zz9000-firmware and custom_modeline.h in zz9000-drivers, both
 * GPL-3.0-or-later; 16-bit writes on Zorro II and III alike */
#define CAP_CUSTOM_MODE   (1 << 7)    /* REG_FW_CAPS bit: custom modelines   */
#define REG_CUSTOM_PARAM  0x52
#define REG_CUSTOM_VALUE  0x54
#define REG_CUSTOM_SELECT 0x56
#define REG_CUSTOM_COMMIT 0x58
#define CUSTOM_SLOT       20
#define CUSTOM_OK         1           /* the commit status: 2 invalid, 3 PLL */
#define CP_HRES    0                  /* PARAM ids                           */
#define CP_VRES    1
#define CP_HSTART  2
#define CP_HEND    3
#define CP_HTOTAL  4
#define CP_VSTART  5
#define CP_VEND    6
#define CP_VTOTAL  7
#define CP_POLARITY 8
#define CP_MUL     13
#define CP_DIV     14
#define CP_DIV2    15
#define CUSTOM_MIN_W   320
#define CUSTOM_MAX_W   2560
#define CUSTOM_MIN_H   200
#define CUSTOM_MAX_TOTAL 4095
#define CUSTOM_MIN_HZ  25000000UL     /* pixel clock limits                  */
#define CUSTOM_MAX_HZ  165000000UL

#define VRAM_OFFSET     0x10000
#define CAPTURE_OFFSET  0xe00000      /* native video capture buffer         */
#define CAPTURE_OFF_OLD 0xdff2f8      /* ... the older "tuned" origin        */
#define VRAM_LIMIT      0xdf0000      /* Prism's bitmaps stay below both     */
                                      /* (firmware before 2.9.0)             */
#define FW_CAPTURE_HEAP 0x0209        /* firmware 2.9.0: capture in its heap */
/* XACP-ZZ9000 (Xanxi, #63) is a firmware of its own on MNT's 1.x line:
 * it reports 1.19 and up. Its blitter ops, GFXData mailbox, mode ids and
 * capture origins are the 1.x ones Prism uses; what it lacks (config
 * keys, capability bits, DPMS, overlay) reads as 0 or is gated off. */
#define FW_XACP_MIN     0x0113

/* capture output modes (ZZ9000.CFG videocap_mode) */
#define VMODE_800x600   1
#define VMODE_1080P_60  5
#define VMODE_720x576   6
#define VMODE_1080P_50  7
#define VMODE_1080P_SYNC 0x100
#define CFG_KEY_VCAP_MODE 1
#define CAP_SCANOUT_ORIGIN (1 << 6)   /* firmware places the capture itself  */
#define GFXDATA_OFFSET  0x3200000     /* Z3 mailbox, from the board base     */
#define TEMPLATE_OFFSET 0x3210000     /* Z3 staging area (templates, cursor) */
#define TEMPLATE_MAX    0x10000
#define STAGE_MAX_2_9   0x100000      /* the template scratch from 2.9.0 (memorymap.h) */
#define P2D_BLOCK       0x40000       /* P2D's own staging: table + planes   */
#define OP_P2C          7             /* planar to 8-bit chunky              */
#define OP_P2D          8             /* planar to direct colour, via a table */
#define OP_P2D_MASK     20            /* ... written only where a mask plane is set */
#define CFG_KEY_P2D_MASK 41           /* present (value = layout 1) with OP_P2D_MASK */

/* firmware colour modes */
#define CM_8BIT     0
#define CM_565      1
#define CM_32BIT    2
#define CM_555      3

/* Z3 DMA_OP opcodes */
#define OP_DRAWLINE     1
#define OP_FILLRECT     2
#define OP_COPYRECT     3             /* inside one bitmap, overlap allowed  */
#define OP_COPY_NOMASK  4             /* between two bitmaps, with a minterm */
#define OP_TEMPLATE     5             /* 1-bit template to colour            */
#define OP_PAN          10
#define OP_SPRITE_XY    11
#define OP_SPRITE_COLOR 12            /* one of the cursor's three colours   */
#define OP_SPRITE_BITMAP 13           /* cursor image, two bitplanes         */
#define OP_SET_SPLIT    16
#define OP_SET_PALETTE  17
#define OP_VIDEO_OVERLAY 19           /* BlitterStudio firmware 2.8+: see zz_OverlaySet */

#define MINTERM_SRC     12            /* firmware enum value: plain copy     */
#define ZZ_CURSOR_W     32            /* the firmware cursor is 32x48        */
#define ZZ_CURSOR_H     48

/* GFXData field offsets (struct is #pragma pack(4) on the ARM side) */
#define GD_OFFSET0   0
#define GD_OFFSET1   4
#define GD_RGB0      8
#define GD_RGB1      12
#define GD_X2        20
#define GD_Y1        26
#define GD_Y2        28
#define GD_USER2     36
#define GD_USER3     38
#define GD_PITCH0    40
#define GD_PITCH1    42
#define GD_U8USER1   49               /* draw mode                           */
#define GD_U8USER2   50               /* line pattern offset                 */
#define GD_U8USER3   51               /* line padding                        */
#define GD_MASK      57
#define GD_MINTERM   58
#define GD_U8OFFSET  59
#define GD_X0        16
#define GD_X1        18
#define GD_Y0        24
#define GD_USER0     32
#define GD_USER1     34
#define GD_U8USER0   48
#define GD_CLUT1     92

/* A custom modeline as the firmware takes it: active size, sync positions,
 * totals and the pixel clock's PLL tuple (output = 100 MHz * mul / div /
 * div2). The polarity is always 0, see zz_custom_timing. */
struct ZZCustom {
    UWORD w, h, hstart, hend, htotal, vstart, vend, vtotal, mul, div, div2;
};

struct ZZPriv {
    BOOL  z3;
    UBYTE *gfxdata;
    UWORD mode;            /* last MODE value written                    */
    UWORD width;           /* bitmap width in pixels (pan X2)            */
    UBYTE colormode;       /* CM_*                                       */
    ULONG panOffset;
    ULONG capOffset;       /* pan that shows the native capture          */
    ULONG splitBottom;     /* the split's lower part, kept when it ends  */
    BOOL  customCaps;      /* firmware takes custom modelines            */
    BOOL  isCustom;        /* the mode shown is `custom`, not `mode`     */
    BOOL  capture;         /* the monitor shows the Amiga's own video    */
    struct ZZCustom custom;
    UBYTE saved[GD_CLUT1]; /* mailbox header, while the card is borrowed */
    UWORD gammaWant;       /* GAMMA= in hundredths while RTG shows, 0 = none */
    UWORD gammaBoot;       /* the firmware's own, for the Amiga's video  */
    ULONG stageMax;        /* bytes of planar staging at TEMPLATE_OFFSET */
    ULONG p2dOff;          /* P2D's own block at the top of VRAM (0 = none) */
    BOOL  p2dValid;        /* p2dTab is what the block's table holds     */
    BOOL  p2dMask;         /* the firmware has OP_P2D_MASK               */
    UBYTE ropAll;          /* minterm blits: 0 not tried, 1 all sixteen, 2 the four */
    ULONG p2dTab[256];     /* ... the colour table as last written there */
};

static struct ZZPriv zzpriv;

#define W16(b, off, v) (*(volatile UWORD *)((b)->regs + (off)) = (UWORD)(v))
#define R16(b, off)    (*(volatile UWORD *)((b)->regs + (off)))

#define GD8(p, off, v)  (*(volatile UBYTE *)((p)->gfxdata + (off)) = (UBYTE)(v))
#define GD16(p, off, v) (*(volatile UWORD *)((p)->gfxdata + (off)) = (UWORD)(v))
#define GD32(p, off, v) (*(volatile ULONG *)((p)->gfxdata + (off)) = (ULONG)(v))

/* Every write into the mailbox is a Zorro III cycle, about 0.6 us on the
 * A4000's 68060 (profiled 2026-10-14: the nine field writes of an 8x8 fill
 * were a fifth of its time, the fifteen of a 4-character Text a quarter).
 * So the fields an op sets together go in one 32-bit write where they are
 * neighbours: x[0..1], y[0..1], pitch[0..1], user[0..1], user[2..3],
 * u8_user[0..1] (PAIR puts the lower offset in the high half).
 *
 * Every field an op uses is written every time. Writing only the fields
 * that changed since the last op (as the Cirrus driver does with its
 * registers) took the A4000 down: the firmware converts the header's
 * fields in place as it reads them, so after an op the card holds x[],
 * y[], user[], pitch[] and offset[1] byte-swapped and offset[0] zero (read
 * back on the A4000, 2026-10-14); only rgb[], u8_user[], mask and minterm
 * stay as written. A field left over from the last op is garbage to the
 * next, and a template op with a swapped source offset hung the card and
 * the bus with it. */
#define PAIR(hi, lo)    (((ULONG)(UWORD)(hi) << 16) | (UWORD)(lo))

/* Z3: the mailbox is ordinary card memory; make sure a copyback 060 cache
 * has pushed it before the firmware is told to read it. */
static void z3_kick(struct PrismBoard *b, UWORD op)
{
    CacheClearU();
    W16(b, REG_DMA_OP, op);
}

/* ---- blitter (Zorro III) --------------------------------------------
 * One command = fill the mailbox, write the opcode to DMA_OP. The firmware
 * runs it before the write cycle ends, so a call returns with the blit
 * done. The mailbox is shared by every task that draws and by the cursor,
 * so each command is built and sent under Forbid().
 *
 * Pitches for fills and copies are in 32-bit words (Prism rows are
 * multiples of 4 bytes); the template op takes bytes. A colour goes in so
 * that the mailbox bytes are the pixel bytes in VRAM order - except
 * 8-bit, where the firmware takes the last byte. */
static ULONG zz_colour(UBYTE bpp, ULONG c)
{
    return bpp == 2 ? c << 16 : c;
}

static UBYTE zz_cm(UBYTE bpp)
{
    return bpp == 4 ? CM_32BIT : bpp == 2 ? CM_565 : CM_8BIT;
}

static void zz_FillRectMode(struct PrismBoard *b, ULONG dst, ULONG pitch, UBYTE bpp,
                        UWORD x, UWORD y, UWORD w, UWORD h, ULONG colour, UBYTE cm)
{
    struct ZZPriv *p = b->priv;
    Forbid();
    GD32(p, GD_OFFSET0, dst);
    GD16(p, GD_PITCH0, pitch >> 2);
    GD8(p, GD_U8USER0, cm);
    GD8(p, GD_MASK, 0xff);
    GD32(p, GD_RGB0, zz_colour(bpp, colour));
    GD32(p, GD_X0, PAIR(x, w));
    GD32(p, GD_Y0, PAIR(y, h));
    W16(b, REG_DMA_OP, OP_FILLRECT);
    Permit();
}

static void zz_FillRect(struct PrismBoard *b, ULONG dst, ULONG pitch, UBYTE bpp,
                        UWORD x, UWORD y, UWORD w, UWORD h, ULONG colour)
{
    zz_FillRectMode(b,dst,pitch,bpp,x,y,w,h,colour,zz_cm(bpp));
}

static void zz_CopyRect(struct PrismBoard *b, ULONG base, ULONG pitch, UBYTE bpp,
                        UWORD sx, UWORD sy, UWORD dx, UWORD dy, UWORD w, UWORD h)
{
    struct ZZPriv *p = b->priv;
    Forbid();
    GD32(p, GD_OFFSET0, base);
    GD32(p, GD_OFFSET1, base);
    GD16(p, GD_PITCH0, pitch >> 2);
    GD16(p, GD_X2, sx);
    GD16(p, GD_Y2, sy);
    GD32(p, GD_X0, PAIR(dx, w));
    GD32(p, GD_Y0, PAIR(dy, h));
    GD8(p, GD_U8USER0, zz_cm(bpp));
    GD8(p, GD_MASK, 0xff);
    W16(b, REG_DMA_OP, OP_COPYRECT);
    Permit();
}

static void zz_CopyBetweenOp(struct PrismBoard *b, ULONG src, ULONG spitch, ULONG dst,
                             ULONG dpitch, UWORD wbytes, UWORD h, UBYTE minterm)
{
    struct ZZPriv *p = b->priv;
    /* byte geometry: an 8-bit copy whose rows start at src and dst. The
     * firmware wants row starts on 32-bit words; the odd bytes become x. */
    Forbid();
    GD32(p, GD_OFFSET1, src & ~3UL);
    GD32(p, GD_PITCH0, PAIR(dpitch >> 2, spitch >> 2));
    GD16(p, GD_X2, src & 3);
    GD16(p, GD_Y2, 0);
    GD32(p, GD_OFFSET0, dst & ~3UL);
    GD32(p, GD_X0, PAIR(dst & 3, wbytes));
    GD32(p, GD_Y0, PAIR(0, h));
    GD8(p, GD_MINTERM, minterm);
    GD8(p, GD_U8USER0, CM_8BIT);
    W16(b, REG_DMA_OP, OP_COPY_NOMASK);
    Permit();
}

static void zz_CopyBetween(struct PrismBoard *b, ULONG src, ULONG spitch, ULONG dst,
                           ULONG dpitch, UWORD wbytes, UWORD h)
{
    struct ZZPriv *p = b->priv;
    /* the plain copy as before the rop (the friend-blit path the speed gate times) */
    Forbid();
    GD32(p, GD_OFFSET1, src & ~3UL);
    GD32(p, GD_PITCH0, PAIR(dpitch >> 2, spitch >> 2));
    GD16(p, GD_X2, src & 3);
    GD16(p, GD_Y2, 0);
    GD32(p, GD_OFFSET0, dst & ~3UL);
    GD32(p, GD_X0, PAIR(dst & 3, wbytes));
    GD32(p, GD_Y0, PAIR(0, h));
    GD8(p, GD_MINTERM, MINTERM_SRC);
    GD8(p, GD_U8USER0, CM_8BIT);
    W16(b, REG_DMA_OP, OP_COPY_NOMASK);
    Permit();
}

static BOOL zz_ExpandRectMode(struct PrismBoard *b, ULONG dst, ULONG pitch, UBYTE bpp,
                          UWORD x, UWORD y, UWORD w, UWORD h, const UBYTE *tmpl, ULONG mod,
                          ULONG fg, ULONG bg, BOOL transparent, UBYTE cm)
{
    struct ZZPriv *p = b->priv;
    ULONG rb = ((ULONG)w + 7) >> 3, n;
    volatile UBYTE *o = b->regs + TEMPLATE_OFFSET;
    UWORD r;

    if (!w || !h || bpp == 3 || rb * h > TEMPLATE_MAX)
        return FALSE;
    Forbid();
    for (r = 0; r < h; r++, tmpl += mod) {
        /* longs where they fit: each card access costs the same */
        for (n = 0; n + 4 <= rb; n += 4, o += 4)
            *(volatile ULONG *)o = *(const ULONG *)(tmpl + n);
        for (; n < rb; n++)
            *o++ = tmpl[n];
    }
    GD32(p, GD_X0, PAIR(x, w));
    GD16(p, GD_X2, 0);
    GD32(p, GD_Y0, PAIR(y, h));
    GD16(p, GD_Y2, 0);
    GD32(p, GD_OFFSET0, dst);
    GD32(p, GD_OFFSET1, TEMPLATE_OFFSET - VRAM_OFFSET);
    GD32(p, GD_PITCH0, PAIR(pitch, rb));          /* this op: pitches in bytes */
    GD32(p, GD_RGB0, zz_colour(bpp, fg));
    GD32(p, GD_RGB1, zz_colour(bpp, bg));
    GD16(p, GD_U8USER0, (cm << 8) | (transparent ? 0 : 1));   /* cm; JAM1 : JAM2 */
    GD8(p, GD_MASK, 0xff);
    W16(b, REG_DMA_OP, OP_TEMPLATE);
    Permit();
    return TRUE;
}

static BOOL zz_ExpandRect(struct PrismBoard *b, ULONG dst, ULONG pitch, UBYTE bpp,
                          UWORD x, UWORD y, UWORD w, UWORD h, const UBYTE *tmpl, ULONG mod,
                          ULONG fg, ULONG bg, BOOL transparent)
{
    return zz_ExpandRectMode(b,dst,pitch,bpp,x,y,w,h,tmpl,mod,fg,bg,transparent,zz_cm(bpp));
}

/* The firmware's line: e starts at the seed, each step along the longer
 * axis adds S, and when e reaches L it takes L off and steps the shorter
 * axis. Seeded with L/2 that is round(i * S / L) with halves rounded up -
 * the native rule, and Prism's (see line_solid in render.c). */
static void zz_DrawLineMode(struct PrismBoard *b, ULONG dst, ULONG pitch, UBYTE bpp,
                        WORD x, WORD y, WORD dx, WORD dy, ULONG colour, UBYTE cm)
{
    struct ZZPriv *p = b->priv;
    UWORD ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
    UWORD len = ax >= ay ? ax : ay;

    Forbid();
    GD32(p, GD_OFFSET0, dst);
    GD16(p, GD_PITCH0, pitch >> 2);
    GD32(p, GD_U8USER0, (ULONG)cm << 24);         /* cm; JAM1; pattern offset 0; pad 0 */
    GD8(p, GD_MASK, 0xff);
    GD32(p, GD_RGB0, zz_colour(bpp, colour));
    GD32(p, GD_X0, PAIR(x, dx));
    GD32(p, GD_Y0, PAIR(y, dy));
    GD32(p, GD_USER0, PAIR(len, 0xffff));         /* length; solid */
    GD32(p, GD_USER2, PAIR(0, len >> 1));         /* halves round up */
    W16(b, REG_DMA_OP, OP_DRAWLINE);
    Permit();
}

static void zz_DrawLine(struct PrismBoard *b, ULONG dst, ULONG pitch, UBYTE bpp,
                        WORD x, WORD y, WORD dx, WORD dy, ULONG colour)
{
    zz_DrawLineMode(b,dst,pitch,bpp,x,y,dx,dy,colour,zz_cm(bpp));
}

/* No waitBlit and no read after a command. A command is done when the
 * write to DMA_OP ends: the card holds that bus cycle until the ARM has
 * run it. A register read as a fence added nothing and cost one more trip
 * to the ARM for every fill, copy, text and line: 2.5 us on firmware
 * 2.9.1, 6.7 us on 3.0 (A4000/68060, 2026-12-19). Checked there with the
 * 68060's store buffer on: 90,000 reads of the last pixel straight after
 * a fill, some 100 us long, never saw the old value. */

/* Storage limits apply to byte copies regardless of the pixel layout. */
static BOOL zz_storage(struct PrismBoard *b,const struct PrismSurface *s)
{
    return ((struct ZZPriv *)b->priv)->z3 &&
        !(s->pitch & 3) && s->pitch/4<=65535 &&
        s->offset<=b->vramSize && s->allocation<=b->vramSize-s->offset;
}
static BOOL zz_surface(struct PrismBoard *b,const struct PrismSurface *s)
{
    return zz_storage(b,s) && (s->format==PF_CLUT8 ||
        s->format==PF_RGB565BE || s->format==PF_RGB555BE || s->format==PF_BGRA32);
}
/* Fill, line and text colours arrive as raw 16-bit values, so 15-bit
 * surfaces use the 565 commands too: the bytes written are the same, and
 * that is the path tested on the hardware (zz_pan maps 555 to 565 alike). */
static UBYTE zz_surface_cm(const struct PrismSurface *s)
{
    return zz_cm(s->bpp);
}
static enum PrismResult zz_fill(struct PrismBoard *b,const struct PrismSurface *d,
    UWORD x,UWORD y,UWORD w,UWORD h,ULONG c)
{
    if(!zz_surface(b,d)) return PR_DECLINED;
    zz_FillRectMode(b,d->offset,d->pitch,d->bpp,x,y,w,h,c,zz_surface_cm(d));
    return PR_DONE;
}
static enum PrismResult zz_copy(struct PrismBoard *b,const struct PrismSurface *s,
    const struct PrismSurface *d,UWORD sx,UWORD sy,UWORD dx,UWORD dy,UWORD w,UWORD h)
{
    if(!zz_storage(b,s) || !zz_storage(b,d) ||
        ((ULONG)sx+w)*s->bpp>65535 || ((ULONG)dx+w)*d->bpp>65535)
        return PR_DECLINED;
    if(s->offset==d->offset && s->pitch==d->pitch)
        zz_CopyRect(b,s->offset,s->pitch,1,sx*s->bpp,sy,dx*d->bpp,dy,w*d->bpp,h);
    else if((ULONG)w*d->bpp<=65535 && (s->offset+s->allocation<=d->offset ||
                                                    d->offset+d->allocation<=s->offset))
        zz_CopyBetween(b,s->offset+(ULONG)sy*s->pitch+(ULONG)sx*s->bpp,s->pitch,
            d->offset+(ULONG)dy*d->pitch+(ULONG)dx*d->bpp,d->pitch,w*d->bpp,h);
    else return PR_DECLINED;
    return PR_DONE;
}
static enum PrismResult zz_expand(struct PrismBoard *b,const struct PrismSurface *d,
    UWORD x,UWORD y,UWORD w,UWORD h,const UBYTE *src,ULONG mod,ULONG fg,ULONG bg,BOOL tr)
{
    if(!zz_surface(b,d) || d->pitch>65535) return PR_DECLINED;
    if(!zz_ExpandRectMode(b,d->offset,d->pitch,d->bpp,x,y,w,h,src,mod,fg,bg,tr,zz_surface_cm(d)))
        return PR_DECLINED;
    return PR_DONE;
}
static enum PrismResult zz_line(struct PrismBoard *b,const struct PrismSurface *d,
    WORD x,WORD y,WORD dx,WORD dy,ULONG c)
{
    if(!zz_surface(b,d)) return PR_DECLINED;
    zz_DrawLineMode(b,d->offset,d->pitch,d->bpp,x,y,dx,dy,c,zz_surface_cm(d));
    return PR_DONE;
}
/* Does the firmware compute every minterm? Firmware up to 3.0 has only
 * ONLYDST, INVERT, EOR and NEOR right: its copy_rect_nomask hands the
 * source to pixel macros that want it inverted for the odd minterms, and
 * in 8-bit modes they store to column x, not x + the destination's start,
 * so ONLYSRC and AND land up to 3 bytes to the left (seen with ropcheck on
 * the A4000, 2026-10-23; found in gfx.c 2026-12-19). No version number
 * tells a fixed firmware apart, so four minterms are tried once on 8 bytes
 * in P2D's block, the destination one byte off a longword. */
static BOOL zz_rop_probe(struct PrismBoard *b)
{
    static const UBYTE ops[4] = { 1, 4, 8, 13 };  /* NOR, ONLYSRC, AND, NOTONLYDST */
    struct ZZPriv *p = b->priv;
    volatile UBYTE *o = b->vram + p->p2dOff;
    BOOL ok = TRUE;
    UWORD k, i;
    if (!p->p2dOff) return FALSE;
    Forbid();
    for (k = 0; k < 4; k++) {
        for (i = 0; i < 8; i++) {
            o[i] = (UBYTE)(0x35 + i * 0x1d);
            o[17 + i] = (UBYTE)(0x0f ^ (i * 0x53));
        }
        zz_CopyBetweenOp(b, p->p2dOff, 64, p->p2dOff + 17, 64, 8, 1, ops[k]);
        for (i = 0; i < 8; i++) {
            UBYTE sv = (UBYTE)(0x35 + i * 0x1d), dv = (UBYTE)(0x0f ^ (i * 0x53)), r = 0;
            if (ops[k] & 8) r |= sv & dv;
            if (ops[k] & 4) r |= sv & ~dv;
            if (ops[k] & 2) r |= ~sv & dv;
            if (ops[k] & 1) r |= ~sv & ~dv;
            if (o[17 + i] != r) ok = FALSE;
        }
    }
    GD8(p, GD_MINTERM, MINTERM_SRC);
    p->p2dValid = FALSE;               /* the colour table's first bytes were used */
    Permit();
    return ok;
}
/* A minterm blit between two bitmaps (the core's rop): the firmware's
 * copy_rect_nomask with the minterm as Picasso96 numbers it (opcode =
 * BltBitMap minterm >> 4). As bytes, like zz_CopyBetween - every minterm is
 * bitwise, so 16- and 32-bit pixels come out the same. On firmware that
 * gets only four of them right (see zz_rop_probe) the others stay on the
 * CPU. EOR (6) is the one that matters most: layers' window-drag swap. */
static enum PrismResult zz_rop(struct PrismBoard *b,const struct PrismSurface *s,
    const struct PrismSurface *d,UWORD sx,UWORD sy,UWORD dx,UWORD dy,UWORD w,UWORD h,UBYTE mt)
{
    struct ZZPriv *p=b->priv;
    UBYTE op=(UBYTE)((mt>>4)&15);
    if(!p->ropAll) p->ropAll = zz_rop_probe(b) ? 1 : 2;
    if(!(op==2 || op==5 || op==6 || op==9 || (p->ropAll==1 && op!=10)) || s->bpp!=d->bpp ||
        !zz_storage(b,s) || !zz_storage(b,d) || (ULONG)w*d->bpp>65535 ||
        ((ULONG)sx+w)*s->bpp>65535 || ((ULONG)dx+w)*d->bpp>65535)
        return PR_DECLINED;
    zz_CopyBetweenOp(b,s->offset+(ULONG)sy*s->pitch+(ULONG)sx*s->bpp,s->pitch,
        d->offset+(ULONG)dy*d->pitch+(ULONG)dx*d->bpp,d->pitch,(UWORD)(w*d->bpp),h,op);
    GD8(p, GD_MINTERM, MINTERM_SRC);   /* the field stays as written: plain copies after */
    return PR_DONE;
}
/* Planar blits (icons, gadget imagery, planar games), Zorro III: the
 * planes of the source rectangle are staged in the template scratch
 * after a 256-entry pixel table, and P2D builds the 16/32-bit pixels on
 * the card's ARM, as ZZ9000.card's
 * BlitPlanar2Chunky/BlitPlanar2Direct do: only the planar bytes cross the
 * bus, not every converted pixel. Plain copies only (minterm 0xCx, all
 * planes), as the Z3660 driver (whose firmware shares these ops) does.
 * Row sizes follow ZZ9000.card: P2C rows carry two bytes of padding (the
 * firmware's source wrap check fires at the end of an exact row), P2D rows
 * are exact. A table entry is a pixel as it lies in VRAM: B,G,R,0 at 32
 * bits, the 16-bit pixel in the entry's first two bytes. Staging stays
 * under Forbid() like every mailbox user; a blit bigger than the scratch
 * goes to the CPU. */
static enum PrismResult zz_p2d(struct PrismBoard *b, const struct PrismPlanar *src,
                               const struct PrismSurface *d, UWORD sx, UWORD sy,
                               UWORD dx, UWORD dy, UWORD w, UWORD h, UBYTE mt, UBYTE mask,
                               const UBYTE *mplane, ULONG mbpr)
{
    struct ZZPriv *p = b->priv;
    const struct BitMap *bm = src->bitmap;
    BOOL p2c = d->bpp == 1;
    ULONG line = p2c ? ((ULONG)w >> 3) + 2 : (((ULONG)sx & 7) + w + 7) >> 3;
    ULONG plane = line * h, table = p2c ? 0 : 256 * 4;
    volatile UBYTE *o = b->regs + TEMPLATE_OFFSET;
    UBYTE layers = 0xff, i;
    ULONG n;
    UWORD r;
    BOOL own;

    /* 8-bit stays on the CPU: PrismD's p2c (p2c.S) beat staging + P2C,
     * 991 against 530 64x32 blits a second on the A4000 (2026-12-04) */
    if (p2c || !zz_surface(b, d) || (mt & 0xf0) != 0xc0 || mask != 0xff || d->pitch / 4 > 65535 ||
        (d->bpp == 2 && !src->pens16) || w > 32767 || h > 32767 || line > 65535 ||
        table + plane * (bm->Depth + (mplane != NULL)) > p->stageMax)
        return PR_DECLINED;
    own = p->p2dOff && table + plane * (bm->Depth + (mplane != NULL)) <= P2D_BLOCK;
    if (own)
        o = b->vram + p->p2dOff;
    Forbid();
    /* the table: in P2D's own block only the entries that changed are
     * written (a compare in fast RAM against ~100 us of Zorro writes) */
    for (n = 0; table && n < 256; n++, o += 4) {
        ULONG c = src->colours ? src->colours[n] : n * 0x010101UL;
        c = d->bpp == 2 ? (ULONG)src->pens16[n] << 16 :
            (c & 0xff) << 24 | ((c >> 8) & 0xff) << 16 | ((c >> 16) & 0xff) << 8;
        if (!own || !p->p2dValid || p->p2dTab[n] != c)
            *(volatile ULONG *)o = c;
        if (own)
            p->p2dTab[n] = c;
    }
    if (own)
        p->p2dValid = TRUE;
    for (i = 0; i < bm->Depth; i++) {
        const UBYTE *s = (const UBYTE *)bm->Planes[i];
        if (s == (const UBYTE *)-1) {          /* all ones */
            for (n = 0; n < plane; n++)
                *o++ = 0xff;
            continue;
        }
        if (!s) {                              /* no plane: left out */
            layers &= ~(1 << i);
            o += plane;
            continue;
        }
        for (s += (ULONG)sy * bm->BytesPerRow + (sx >> 3), r = 0; r < h; r++, s += bm->BytesPerRow) {
            for (n = 0; n + 4 <= line; n += 4, o += 4)
                *(volatile ULONG *)o = *(const ULONG *)(s + n);
            for (; n < line; n++)
                *o++ = s[n];
        }
    }
    if (mplane) {                              /* OP_P2D_MASK: the mask after the planes */
        const UBYTE *s = mplane + (ULONG)sy * mbpr + (sx >> 3);
        for (r = 0; r < h; r++, s += mbpr) {
            for (n = 0; n + 4 <= line; n += 4, o += 4)
                *(volatile ULONG *)o = *(const ULONG *)(s + n);
            for (; n < line; n++)
                *o++ = s[n];
        }
    }
    /* every field the op reads, every time (the firmware swaps them in place) */
    GD32(p, GD_OFFSET0, d->offset);
    GD32(p, GD_OFFSET1, own ? p->p2dOff : TEMPLATE_OFFSET - VRAM_OFFSET);
    GD32(p, GD_PITCH0, PAIR(d->pitch >> 2, line));
    GD32(p, GD_X0, PAIR(sx & 7, dx));
    GD16(p, GD_X2, w);
    GD32(p, GD_Y0, PAIR(0, dy));
    GD16(p, GD_Y2, h);
    GD32(p, GD_USER0, PAIR(layers, bm->Depth));
    /* the colour mask: all ones at every depth. The firmware's plain copy
     * never looks at it, but Amiberry's ZZ9000 masks with it read as a
     * little-endian long, so 0xffff kept no 16-bit pixel bits at all */
    GD32(p, GD_RGB0, 0xffffffffUL);
    GD8(p, GD_U8USER0, zz_cm(d->bpp));
    GD8(p, GD_MASK, 0xff);
    GD8(p, GD_MINTERM, MINTERM_SRC);
    W16(b, REG_DMA_OP, mplane ? OP_P2D_MASK : p2c ? OP_P2C : OP_P2D);
    Permit();
    return PR_DONE;
}
static enum PrismResult zz_planar(struct PrismBoard *b, const struct PrismPlanar *src,
                                  const struct PrismSurface *d, UWORD sx, UWORD sy,
                                  UWORD dx, UWORD dy, UWORD w, UWORD h, UBYTE mt, UBYTE mask)
{
    return zz_p2d(b, src, d, sx, sy, dx, dy, w, h, mt, mask, NULL, 0);
}
/* Masked planar (icons): firmware with OP_P2D_MASK (config key 41, midwan's
 * zz9000-firmware PR #393) takes the mask as one more plane after the
 * source planes and writes only where its bit is set - a whole icon in one
 * call. Older firmware ignores the opcode, so it is never sent there. */
static enum PrismResult zz_planar_mask(struct PrismBoard *b, const struct PrismPlanar *src,
                                       const struct PrismSurface *d, UWORD sx, UWORD sy,
                                       UWORD dx, UWORD dy, UWORD w, UWORD h, UBYTE mask,
                                       const UBYTE *mplane, ULONG mbpr)
{
    struct ZZPriv *p = b->priv;
    if (!p->p2dMask)
        return PR_DECLINED;
    return zz_p2d(b, src, d, sx, sy, dx, dy, w, h, 0xc0, mask, mplane, mbpr);
}

static const struct PrismOps zz_ops={.fill=zz_fill,.copy=zz_copy,
    .expand=zz_expand,.line=zz_line,.rop=zz_rop,.planar=zz_planar,.planarMask=zz_planar_mask};

/* ---- hardware cursor (Zorro III) ------------------------------------
 * The firmware cursor is 32x48 pixels; the image Prism hands over is 64x64
 * with pens 0-3, so its top-left 32x48 is what shows. It goes over as the
 * stock driver sends it: the three colours (OP_SPRITE_COLOR), then two
 * bitplanes a row, four bytes each (OP_SPRITE_BITMAP). The firmware takes
 * the colours as it reads the image, so they come first. Its one-byte-a-
 * pixel OP_SPRITE_CLUT_BITMAP (14) did the same on the card, but Amiberry's
 * ZZ9000 does not have it and showed no pointer at all (issue #45). */
static void zz_CursorImage(struct PrismBoard *b, const UBYTE *img, const UBYTE *rgb)
{
    struct ZZPriv *p = b->priv;
    volatile UBYTE *o = b->regs + TEMPLATE_OFFSET;
    UWORD x, y;

    Forbid();
    for (x = 0; x < 3; x++) {                     /* pens 1-3: blue, green, red, 0 */
        GD8(p, GD_RGB0 + 0, rgb[x * 3 + 2]);
        GD8(p, GD_RGB0 + 1, rgb[x * 3 + 1]);
        GD8(p, GD_RGB0 + 2, rgb[x * 3 + 0]);
        GD8(p, GD_RGB0 + 3, 0);
        GD8(p, GD_U8OFFSET, x + 1);
        W16(b, REG_DMA_OP, OP_SPRITE_COLOR);
    }
    for (y = 0; y < ZZ_CURSOR_H; y++) {
        const UBYTE *row = img + y * CURSOR_SIZE;
        UBYTE pl[2 * ZZ_CURSOR_W / 8];
        for (x = 0; x < sizeof(pl); x++)
            pl[x] = 0;
        for (x = 0; x < ZZ_CURSOR_W; x++) {
            if (row[x] & 1) pl[x >> 3] |= 0x80 >> (x & 7);
            if (row[x] & 2) pl[ZZ_CURSOR_W / 8 + (x >> 3)] |= 0x80 >> (x & 7);
        }
        for (x = 0; x < sizeof(pl); x++)
            *o++ = pl[x];
    }
    GD32(p, GD_OFFSET1, TEMPLATE_OFFSET - VRAM_OFFSET);
    GD32(p, GD_X0, PAIR(0, ZZ_CURSOR_W));         /* x0 = 0 (no offset), x1 = width  */
    GD32(p, GD_Y0, PAIR(0, ZZ_CURSOR_H));
    W16(b, REG_DMA_OP, OP_SPRITE_BITMAP);
    Permit();
}

static void zz_CursorShow(struct PrismBoard *b, BOOL on)
{
    W16(b, REG_SPRITE_SHOW, on ? 1 : 2);
}

/* ---- video overlay (firmware OP_VIDEO_OVERLAY, BlitterStudio 2.8+) ------
 * The mailbox carries: offset[1] the YUV source in VRAM, pitch[1] its row,
 * x[2]/y[2] its size, x[0],y[0],x[1],y[1] the destination rectangle,
 * user[0] flags (1 colour key on, 2 active), u8_user[4] the YUV variant,
 * u8_user[5] the sub-command (0 set, 1 off) and u32_user[1] the key,
 * which the firmware reads raw (little-endian) and compares with the
 * screen's pixels as they lie in memory: the key bytes go in as stored,
 * right-aligned in the field. The firmware answers in u32_user[0]
 * (0 = ok); a firmware without the op leaves our sentinel there. */
#define GD_X2V       20
#define GD_Y2V       28
#define GD_U8_YUV    52
#define GD_U8_SUBCMD 53
#define GD_U32_0     60
#define GD_U32_1     64
#define GDR32(p, off) (*(volatile ULONG *)((p)->gfxdata + (off)))

static BOOL zz_OverlaySet(struct PrismBoard *b, const struct PrismOverlay *o)
{
    struct ZZPriv *p = b->priv;
    UBYTE variant;
    ULONG status;
    switch (o->srcFormat) {
    case PF_YUV_CGX:    variant = 0; break;
    case PF_YUV_P96:    variant = 1; break;
    case PF_YUV_P96PC:  variant = 2; break;
    case PF_YUV_P96PA:  variant = 3; break;
    case PF_YUV_P96PAPC: variant = 4; break;
    default: return FALSE;
    }
    if (o->screenBpp != 2 && o->screenBpp != 4)
        return FALSE;
    Forbid();
    /* The firmware's master gate for the overlay: the set below answers 0
     * without it, but the layer is never shown (overlay_presentable), and
     * with the board "showing" it Prism stops composing it - a black
     * window on a real card. ZZ9000.card switches it on the same way; a
     * firmware without the feature ignores the write. */
    W16(b, REG_USER1, FEATURE_VIDEO_OVERLAY);
    W16(b, REG_SET_FEATURE, 1);
    GD32(p, GD_OFFSET1, o->srcOff);
    GD16(p, GD_PITCH1, o->srcPitch);
    GD16(p, GD_X2V, o->srcW);
    GD16(p, GD_Y2V, o->srcH);
    GD16(p, GD_X0, o->dstX);
    GD16(p, GD_Y0, o->dstY);
    GD16(p, GD_X1, o->dstW);
    GD16(p, GD_Y1, o->dstH);
    GD16(p, GD_USER0, (o->keyed ? 1 : 0) | 2);
    GD8(p, GD_U8_YUV, variant);
    GD8(p, GD_U8_SUBCMD, 0);
    GD32(p, GD_U32_0, 0xFFFFFFFFUL);              /* the sentinel: no answer */
    GD32(p, GD_U32_1, 0);
    if (o->screenBpp == 4) {
        GD8(p, GD_U32_1 + 0, o->key[0]); GD8(p, GD_U32_1 + 1, o->key[1]);
        GD8(p, GD_U32_1 + 2, o->key[2]); GD8(p, GD_U32_1 + 3, o->key[3]);
    } else {
        GD8(p, GD_U32_1 + 2, o->key[0]); GD8(p, GD_U32_1 + 3, o->key[1]);
    }
    z3_kick(b, OP_VIDEO_OVERLAY);
    (void)R16(b, REG_DMA_OP);                      /* synchronous: a fence */
    CacheClearU();
    status = GDR32(p, GD_U32_0);
    Permit();
    return status == 0;                           /* else: refused, or no such op (sentinel) */
}

/* Monitor power (POWERSAVE), firmware 2.7+: the card feature DPMS gates the
 * video formatter's syncs - 0 on, 1 standby, 2 suspend, 3 off. Prism's
 * level 1 (blank) has no ZZ9000 equivalent and becomes standby. */
static void zz_SetPower(struct PrismBoard *b, UBYTE level)
{
    static const UBYTE dpms[5] = { 0, 1, 1, 2, 3 };
    Forbid();
    W16(b, REG_USER1, FEATURE_DPMS);
    W16(b, REG_SET_FEATURE, dpms[level < 5 ? level : 4]);
    Permit();
}

static void zz_OverlayOff(struct PrismBoard *b)
{
    struct ZZPriv *p = b->priv;
    Forbid();
    GD8(p, GD_U8_SUBCMD, 1);
    GD32(p, GD_U32_0, 0xFFFFFFFFUL);
    z3_kick(b, OP_VIDEO_OVERLAY);
    (void)R16(b, REG_DMA_OP);
    W16(b, REG_USER1, FEATURE_VIDEO_OVERLAY);     /* the gate closed again */
    W16(b, REG_SET_FEATURE, 0);
    Permit();
}

static void zz_CursorMove(struct PrismBoard *b, WORD x, WORD y)
{
    struct ZZPriv *p = b->priv;
    Forbid();
    GD16(p, GD_X0, x);
    GD16(p, GD_Y0, y);
    W16(b, REG_DMA_OP, OP_SPRITE_XY);
    Permit();
}

/* Firmware modeline ids, by output size, with the refresh each one really
 * has (from its timing in zz9000-drivers rtg/mode_timing.h: 640x400 is a
 * 640x480 frame). */
static const struct { UWORD w, h; UBYTE id, hz; } zz_modes[] = {
    { 1280,  720,  0, 60 }, {  800,  600,  1, 60 }, {  640,  480,  2, 60 },
    { 1024,  768,  3, 60 }, { 1280, 1024,  4, 60 }, { 1920, 1080,  5, 60 },
    {  720,  576,  6, 50 }, {  720,  480,  8, 60 }, {  640,  512,  9, 60 },
    { 1600, 1200, 10, 60 }, { 2560, 1440, 11, 30 }, {  640,  400, 16, 60 },
    { 1920,  800, 17, 60 },
};

static int zz_mode_index(UWORD w, UWORD h)
{
    int i;
    for (i = 0; i < (int)(sizeof(zz_modes) / sizeof(zz_modes[0])); i++)
        if (zz_modes[i].w == w && zz_modes[i].h == h)
            return i;
    return -1;
}

static void zz_pan(struct PrismBoard *b)
{
    struct ZZPriv *p = b->priv;
    /* 15-bit is panned as 565: same bytes per pixel */
    UBYTE cm = (p->colormode == CM_555) ? CM_565 : p->colormode;

    if (p->z3) {
        Forbid();
        GD32(p, GD_OFFSET0, p->panOffset);
        GD32(p, GD_X0, PAIR(0, p->width));
        GD16(p, GD_Y0, 0);
        GD8(p, GD_U8USER0, cm);
        z3_kick(b, OP_PAN);
        Permit();
    } else {
        W16(b, REG_X1, 0);
        W16(b, REG_Y1, 0);
        W16(b, REG_X2, p->width);
        W16(b, REG_COLORMODE, cm);
        W16(b, REG_PAN_HI, p->panOffset >> 16);
        W16(b, REG_PAN_LO, p->panOffset & 0xffff);
    }
}

/* ---- custom modelines (firmware 2.8.0+) --------------------------------
 * A size the firmware has no preset for, or a refresh rate its preset does
 * not run at: Prism computes the timing and the PLL tuple, the firmware
 * checks them and applies them in one transaction (SELECT, PARAM/VALUE
 * pairs, COMMIT, then read the status). The arithmetic is host-tested
 * (tests/zz9000_modes.c); it is all 32-bit integer, since the 68060 traps
 * on 64-bit divides and there is no FPU to count on. */

/* floor(100 MHz * mul / den) and the remainder, without a 64-bit product:
 * the quotient of the whole part, then mul additions of the remainder. */
static ULONG zz_mul_100mhz(ULONG mul, ULONG den, ULONG *rem)
{
    ULONG q = mul * (100000000UL / den), r = 0, r1 = 100000000UL % den, i;
    for (i = 0; i < mul; i++) {
        r += r1;
        if (r >= den) {
            r -= den;
            q++;
        }
    }
    *rem = r;
    return q;
}

/* The pixel clock of a PLL tuple, 0 for a tuple the firmware's PLL setup
 * refuses (a 100 MHz reference, 20..100 MHz phase detector, 1000..1500 MHz
 * VCO). Ported from zz_custom_clock_hz in zz9000-firmware's
 * zz_custom_mode.h (GPL-3.0-or-later): the same rounding. */
static ULONG zz_clock_hz(UWORD mul, UWORD div, UWORD div2)
{
    ULONG den, q, r;
    if (mul < 2 || mul > 64 || div < 1 || div > 5 || div2 < 1 || div2 > 128 ||
        100UL * mul < 1000UL * div || 100UL * mul > 1500UL * div)
        return 0;
    den = (ULONG)div * div2;
    q = zz_mul_100mhz(mul, den, &r);
    return r >= den - den / 2 ? q + 1 : q;
}

/* The nearest legal PLL tuple for a pixel clock, stored in t, and the clock
 * it gives; 0 if the request is outside 25..165 MHz or the best tuple is
 * more than 0.5% off. Ported from zz_custom_resolve_clock in the same
 * header: the same search order, so the same tuple (ties keep the first). */
static ULONG zz_resolve_clock(ULONG requested, struct ZZCustom *t)
{
    ULONG best_error = 0xffffffffUL, best_hz = 0;
    UWORD mul, div, best_mul = 0, best_div = 0, best_div2 = 0;

    if (requested < CUSTOM_MIN_HZ || requested > CUSTOM_MAX_HZ)
        return 0;
    for (div = 1; div <= 5 && best_error != 0; div++)
        for (mul = 10 * div; mul <= 64 && mul <= 15 * div && best_error != 0; mul++) {
            ULONG rem, output_div, candidate;
            output_div = zz_mul_100mhz(mul, requested * div, &rem);
            for (candidate = output_div; candidate <= output_div + 1 && best_error != 0;
                 candidate++) {
                ULONG hz, error;
                if (candidate < 1 || candidate > 128)
                    continue;
                hz = zz_clock_hz(mul, div, (UWORD)candidate);
                if (hz < CUSTOM_MIN_HZ || hz > CUSTOM_MAX_HZ)
                    continue;
                error = hz > requested ? hz - requested : requested - hz;
                if (error < best_error) {
                    best_error = error;
                    best_hz = hz;
                    best_mul = mul;
                    best_div = div;
                    best_div2 = (UWORD)candidate;
                }
            }
        }
    if (!best_hz || best_error > udiv(requested, 200))
        return 0;
    t->mul = best_mul;
    t->div = best_div;
    t->div2 = best_div2;
    return best_hz;
}

/* The firmware's geometry limits (zz_custom_geometry_valid, polarity aside) */
static BOOL zz_geometry_ok(const struct ZZCustom *t)
{
    return t->w >= CUSTOM_MIN_W && t->w <= CUSTOM_MAX_W && !(t->w & 7) && t->h >= CUSTOM_MIN_H &&
           t->w < t->hstart && t->hstart < t->hend && t->hend < t->htotal &&
           t->htotal <= CUSTOM_MAX_TOTAL && t->h < t->vstart && t->vstart < t->vend &&
           t->vend < t->vtotal && t->vtotal <= CUSTOM_MAX_TOTAL;
}

/* VESA GTF, as drv_picasso2.c's p2_gtf has it, for the firmware's limits:
 * 8-pixel cells, sync 8% of the line, 550 us of vertical sync and back
 * porch, 1 line of front porch, 3 sync lines. The blanking share is
 * C' - M' * hperiod with at least 20%, as the standard has it. */
static BOOL zz_gtf(ULONG w, ULONG h, ULONG hz, struct ZZCustom *t)
{
    ULONG hperiod, vsbp, duty10, hblank, htotal, hsync, hfront;

    hperiod = (1000000000UL / hz - 550000UL) / (h + 1);      /* a line, in ns */
    if (!hperiod)
        return FALSE;
    vsbp = (550000UL + hperiod / 2) / hperiod;               /* sync + back porch, lines */
    if (vsbp < 4)
        vsbp = 4;
    duty10 = udiv(3 * hperiod, 1000);                           /* M' * hperiod, tenths */
    duty10 = duty10 < 100 ? 300 - duty10 : 200;              /* blanking, at least 20% */
    hblank = (w * duty10 / (1000 - duty10) + 8) / 16 * 16;
    htotal = w + hblank;
    hsync = (udiv(htotal * 8, 100) + 4) / 8 * 8;
    if (hblank / 2 < hsync + 8)          /* no room for the sync in the blanking */
        return FALSE;
    hfront = hblank / 2 - hsync;
    if (htotal > CUSTOM_MAX_TOTAL || h + 1 + vsbp > CUSTOM_MAX_TOTAL)
        return FALSE;
    t->hstart = w + hfront;
    t->hend = t->hstart + hsync;
    t->htotal = htotal;
    t->vstart = h + 1;
    t->vend = h + 4;
    t->vtotal = h + 1 + vsbp;
    return TRUE;
}

/* VESA CVT reduced blanking (v1), for what GTF would need more than 165 MHz:
 * a line of w + 160 pixels (front porch 48, sync 32, back porch 80), 3 lines
 * of front porch, a vertical sync of 4 to 10 lines by aspect ratio, 6 lines
 * of back porch at least, and a blank of at least 460 us. */
static BOOL zz_cvt_rb(ULONG w, ULONG h, ULONG hz, struct ZZCustom *t)
{
    ULONG hperiod, vbi, vsync;

    hperiod = (1000000000UL / hz - 460000UL) / h;
    if (!hperiod)
        return FALSE;
    vsync = udiv(h * 4, 3) == w ? 4 : udiv(h * 16, 9) == w ? 5 : udiv(h * 16, 10) == w ? 6 :
            h * 5 / 4 == w || udiv(h * 15, 9) == w ? 7 : 10;
    vbi = 460000UL / hperiod + 1;
    if (vbi < 3 + vsync + 6)
        vbi = 3 + vsync + 6;
    t->hstart = w + 48;
    t->hend = w + 80;
    t->htotal = w + 160;
    t->vstart = h + 3;
    t->vend = h + 3 + vsync;
    t->vtotal = h + vbi;
    if (h + vbi > CUSTOM_MAX_TOTAL)
        return FALSE;
    return TRUE;
}

/* Timing for w x h at hz (Hz): GTF, or CVT-RB when GTF's pixel clock is
 * over 165 MHz; then the PLL tuple, and the refresh rate the tuple really
 * gives in *achieved. FALSE for anything outside the firmware's limits.
 *
 * The sync polarity is 0 (both positive) throughout. The firmware has one
 * polarity bit for both syncs, the formatter takes a single bit, so a
 * timing's own mixed polarity (GTF: HSync negative, VSync positive; CVT-RB
 * the other way round) cannot be passed on; the output is HDMI/DVI, where
 * the sink takes its timing from the blanking and the sync polarity carries
 * nothing. */
static BOOL zz_custom_timing(UWORD w, UWORD h, UBYTE hz, struct ZZCustom *t, UBYTE *achieved)
{
    ULONG req, frame, clk;

    if (w < CUSTOM_MIN_W || w > CUSTOM_MAX_W || (w & 7) || h < CUSTOM_MIN_H || hz < 30 || hz > 120)
        return FALSE;
    t->w = w;
    t->h = h;
    if (!zz_gtf(w, h, hz, t) || !zz_geometry_ok(t))
        return FALSE;
    req = (ULONG)t->htotal * t->vtotal * hz;       /* totals <= 4095: fits 32 bits */
    if (req > CUSTOM_MAX_HZ) {
        if (!zz_cvt_rb(w, h, hz, t) || !zz_geometry_ok(t))
            return FALSE;
        req = (ULONG)t->htotal * t->vtotal * hz;
    }
    if (!(clk = zz_resolve_clock(req, t)))
        return FALSE;
    frame = (ULONG)t->htotal * t->vtotal;
    *achieved = (UBYTE)((clk + frame / 2) / frame);
    return TRUE;
}

static void zz_param(struct PrismBoard *b, UWORD id, UWORD value)
{
    W16(b, REG_CUSTOM_PARAM, id);
    W16(b, REG_CUSTOM_VALUE, value);
}

/* Stage a custom modeline and commit it; the commit's colour mode is the
 * real format (no scaling on custom modes). A firmware that refuses keeps
 * or restores the output it had. */
static BOOL zz_commit_custom(struct PrismBoard *b, const struct ZZCustom *t, UBYTE cm)
{
    W16(b, REG_CUSTOM_SELECT, CUSTOM_SLOT);
    zz_param(b, CP_HRES, t->w);
    zz_param(b, CP_VRES, t->h);
    zz_param(b, CP_HSTART, t->hstart);
    zz_param(b, CP_HEND, t->hend);
    zz_param(b, CP_HTOTAL, t->htotal);
    zz_param(b, CP_VSTART, t->vstart);
    zz_param(b, CP_VEND, t->vend);
    zz_param(b, CP_VTOTAL, t->vtotal);
    zz_param(b, CP_POLARITY, 0);
    zz_param(b, CP_MUL, t->mul);
    zz_param(b, CP_DIV, t->div);
    zz_param(b, CP_DIV2, t->div2);
    W16(b, REG_CUSTOM_COMMIT, CUSTOM_SLOT | (cm << 8));
    return R16(b, REG_CUSTOM_COMMIT) == CUSTOM_OK;
}

/* the bit zz_check sets in its result for a custom mode (the preset ones
 * are the 16-bit MODE register value) */
#define ZZ_CHK_CUSTOM 0x10000L

/* Validate a mode without touching the card: returns the MODE register
 * value for a preset, or ZZ_CHK_CUSTOM | colormode << 8 with the timing in
 * *t for a custom one, or -1; fills m->bytesPerRow and m->refresh (the rate
 * the mode will really run at) and the firmware colour mode.
 *
 * A size with a preset keeps the preset when the refresh is 0 or within 1 Hz
 * of the preset's (a firmware without custom modes ignores the refresh, as
 * it always did). Anything else needs the capability and a timing inside the
 * firmware's limits. Custom modes are not pixel-doubled, so the small sizes
 * (below 640x480) are presets only. */
static LONG zz_check(struct PrismBoard *b, struct PrismMode *m, UBYTE *cmOut, struct ZZCustom *t)
{
    struct ZZPriv *p = b->priv;
    UWORD ow = m->width, oh = m->height, scale = 0;
    int i;
    UBYTE cm, bpp, hz = 0;
    ULONG bpr;
    LONG res;

    switch (m->format) {
    case PF_CLUT8:    cm = CM_8BIT;  bpp = 1; break;
    case PF_RGB565BE: cm = CM_565;   bpp = 2; break;
    case PF_RGB555BE: cm = CM_555;   bpp = 2; break;
    case PF_BGRA32:   cm = CM_32BIT; bpp = 4; break;
    default:          return -1;
    }
    if (m->width < 320 || m->height < 200)
        return -1;
    if (m->pitchPixels && (m->pitchPixels < m->width || m->pitchPixels > 8192))
        return -1;
    bpr = (ULONG)(m->pitchPixels ? m->pitchPixels : m->width) * bpp;
    if (bpr * m->height > b->vramSize)
        return -1;
    /* small modes are shown pixel-doubled inside the 2x output mode */
    if (m->width < 640 && m->height < 480) {
        ow = m->width * 2;
        oh = m->height * 2;
        scale = 3;
    }
    i = zz_mode_index(ow, oh);
    if (i >= 0 && (!p->customCaps || !m->refresh || (m->refresh + 1 >= zz_modes[i].hz &&
                                                      m->refresh <= zz_modes[i].hz + 1))) {
        res = zz_modes[i].id | (cm << 8) | (scale << 12);
        hz = zz_modes[i].hz;
    } else if (p->customCaps && !scale &&
               zz_custom_timing(m->width, m->height, m->refresh ? m->refresh : 60, t, &hz)) {
        res = ZZ_CHK_CUSTOM | (cm << 8);
    } else
        return -1;
    m->bytesPerRow = bpr;
    m->refresh = hz;
    *cmOut = cm;
    return res;
}

static BOOL zz_CheckMode(struct PrismBoard *b, struct PrismMode *m)
{
    struct ZZCustom t;
    UBYTE cm;
    return zz_check(b, m, &cm, &t) >= 0;
}

/* Show what the card is set to: a preset is one MODE write, a custom
 * modeline a staged transaction. FALSE if the firmware refuses it. */
static BOOL zz_apply(struct PrismBoard *b)
{
    struct ZZPriv *p = b->priv;

    if (p->isCustom)
        return zz_commit_custom(b, &p->custom, p->colormode);
    W16(b, REG_MODE, p->mode);
    return TRUE;
}

/* the monitor to the Amiga's video: the pan on the capture, capture on */
static void zz_show_native(struct PrismBoard *b)
{
    struct ZZPriv *p = b->priv;

    W16(b, REG_PAN_HI, p->capOffset >> 16);
    W16(b, REG_PAN_LO, p->capOffset & 0xffff);
    W16(b, REG_CAPTURE, 1);
    p->capture = TRUE;
}

static BOOL zz_SetMode(struct PrismBoard *b, struct PrismMode *m)
{
    struct ZZPriv *p = b->priv;
    struct ZZCustom t;
    LONG mode;
    UBYTE cm;

    if ((mode = zz_check(b, m, &cm, &t)) < 0)
        return FALSE;
    W16(b, REG_CAPTURE, 0);
    if (mode & ZZ_CHK_CUSTOM) {
        if (!zz_commit_custom(b, &t, cm)) {
            /* the firmware kept the output it had; the capture switch
             * is ours to put back */
            if (p->capture)
                zz_show_native(b);
            return FALSE;
        }
        p->isCustom = TRUE;
        p->custom = t;
    } else {
        p->isCustom = FALSE;
        p->mode = mode;
        W16(b, REG_MODE, p->mode);
    }
    p->width = m->pitchPixels ? m->pitchPixels : m->width;   /* the pan width: the row's pixels */
    p->colormode = cm;
    p->capture = FALSE;
    zz_pan(b);
    return TRUE;
}

static void zz_SetDisplayStart(struct PrismBoard *b, ULONG off)
{
    struct ZZPriv *p = b->priv;
    p->panOffset = off;
    if (p->width)              /* before the first mode set: just remember it */
        zz_pan(b);
}

/* Screen dragging (PrismBoard.setSplit, the firmware's SetSplitPosition):
 * the lines above `line` from the pan address, the ones below from
 * `bottom` - the firmware restarts its video DMA there at that line, and
 * takes a new line at the next vertical blank. Any offset will do.
 * The offset, though, it takes at once: ending a split with offset 0
 * showed what lies at VRAM 0 below the old line until that blank (a flash
 * of another screen at the end of a drag), so the end keeps the last one. */
static BOOL zz_SetSplit(struct PrismBoard *b, ULONG top, ULONG bottom, UWORD line)
{
    struct ZZPriv *p = b->priv;
    if (!line)
        bottom = p->splitBottom;
    else {
        zz_SetDisplayStart(b, top);
        p->splitBottom = bottom;
    }
    if (p->z3) {
        Forbid();
        GD32(p, GD_OFFSET0, bottom);
        GD16(p, GD_Y0, line);
        z3_kick(b, OP_SET_SPLIT);
        Permit();
    } else {
        W16(b, REG_BLIT_SRC_HI, bottom >> 16);
        W16(b, REG_BLIT_SRC_LO, bottom & 0xffff);
        W16(b, REG_SPLIT_POS, line);
    }
    return TRUE;
}

static void zz_SetPalette(struct PrismBoard *b, UWORD first, UWORD count,
                          const UBYTE *rgb)
{
    struct ZZPriv *p = b->priv;
    UWORD i;

    if (first >= 256)
        return;
    if (first + count > 256)
        count = 256 - first;

    if (p->z3) {
        Forbid();
        for (i = 0; i < count * 3; i++)
            GD8(p, GD_CLUT1 + i, rgb[i]);
        GD32(p, GD_USER0, PAIR(first, count));
        GD8(p, GD_U8USER0, 0);           /* primary palette */
        z3_kick(b, OP_SET_PALETTE);
        Permit();
    } else {
        for (i = 0; i < count; i++, rgb += 3) {
            W16(b, REG_CX_DATA_HI, ((first + i) << 8) | rgb[0]);
            W16(b, REG_CX_DATA_LO, (rgb[1] << 8) | rgb[2]);
            W16(b, REG_CX_OP, 3);
            W16(b, REG_CX_OP, 0);
        }
    }
}

/* GAMMA= goes to the firmware's output gamma while a PrismRTG screen is
 * on the monitor; the Amiga's own video gets back the firmware's boot
 * gamma (ZZ9000.CFG's) */
static void zz_SetSwitch(struct PrismBoard *b, BOOL rtg)
{
    struct ZZPriv *p = b->priv;

    if (rtg) {
        W16(b, REG_CAPTURE, 0);
        p->capture = FALSE;
        zz_apply(b);
        zz_pan(b);
        if (p->gammaWant)
            W16(b, REG_GAMMA, p->gammaWant);
    } else {
        zz_show_native(b);
        if (p->gammaWant)
            W16(b, REG_GAMMA, p->gammaBoot);
    }
}

/* Output gamma: a LUT after the firmware's pixel unpack curves every pixel
 * at scan-out, at every depth, with the curve Prism uses for palettes (out
 * = in ^ (1 / gamma)). Prism uses it only on firmware that answers config
 * key 40, the boot gamma: that firmware also puts the boot gamma back at
 * every Amiga reset, so a reboot with a PrismRTG screen up does not leave
 * Prism's curve behind for the next start to take as the card's own. An
 * older firmware (or a bitstream without the LUT stage) has no key 40, and
 * PrismD curves the palettes itself. */
static BOOL zz_SetGamma(struct PrismBoard *b, UWORD hundredths)
{
    struct ZZPriv *p = b->priv;
    UWORD boot;

    Forbid();                            /* the key register is shared */
    W16(b, REG_CFG_KEY, CFG_KEY_GAMMA_BOOT);
    boot = R16(b, REG_CFG_KEY);
    if (!R16(b, REG_CFG_PRESENT))
        boot = 0;
    Permit();
    if (!boot)
        return FALSE;
    p->gammaBoot = boot;
    p->gammaWant = hundredths;
    return TRUE;                         /* applied at the next setSwitch(TRUE) */
}

static void zz_WaitVBlank(struct PrismBoard *b)
{
    ULONG n;
    /* finish any blank we are in, then wait for the next one to start */
    for (n = 0; n < 200000 && R16(b, REG_VBLANK); n++) ;
    for (n = 0; n < 200000 && !R16(b, REG_VBLANK); n++) ;
}

/* Borrowing the card from Picasso96 (PrismTest): ZZ9000.card remembers the
 * bytes it last put in the mailbox header and skips writing them again, so
 * the header has to go back exactly as it was found. */
static void zz_SaveState(struct PrismBoard *b)
{
    struct ZZPriv *p = b->priv;
    UWORD i;
    if (p->z3)
        for (i = 0; i < GD_CLUT1; i++)
            p->saved[i] = *(volatile UBYTE *)(p->gfxdata + i);
}

static void zz_RestoreState(struct PrismBoard *b)
{
    struct ZZPriv *p = b->priv;
    UWORD i;
    p->p2dValid = FALSE;      /* whoever borrowed the card may have used its VRAM */
    if (p->z3)
        for (i = 0; i < GD_CLUT1; i++)
            GD8(p, i, p->saved[i]);
}

/* The picture memory's cache mode on a 68060 under MMULib. mmu.library maps
 * the whole board cache-inhibited and precise: the CPU waits for every write
 * to end. Imprecise lets it go on while the store buffer writes: 18% more on
 * plain writes and 42% on a colour conversion (A4000, 2027-01-01). Only the
 * VRAM changes (and P2D's staging block at its end). The registers, the
 * mailbox and the template area stay precise, and a precise access waits
 * for the writes before it, so an operation never starts before its data is
 * there. It stays that way until a reboot, also after PrismD has quit: a
 * ZZ9000 on Zorro III offers Picasso96 the same (BIF_CACHEMODECHANGE).
 * mmu.library is used only if it runs already: opening it from disk could
 * set up an MMU nobody asked for. */
static void zz_cache_mode(struct PrismBoard *b)
{
    static const struct TagItem done[] = { { TAG_DONE, 0 } };
    const ULONG bit = MM_MAPP_IMPRECISE;
    ULONG base = (ULONG)b->vram;
    /* with P2D's own staging block right behind the bitmaps */
    ULONG size = (b->vramSize + (zzpriv.p2dOff ? P2D_BLOCK : 0)) & ~0x1fffUL;
    struct MMUContext *ctx[3];
    BOOL ours = TRUE, ok = TRUE;
    int c;

    if (!(SysBase->AttnFlags & (1 << 7)) || !size)     /* AFB_68060 */
        return;
    Forbid();
    mm_MMUBase = FindName(&SysBase->LibList, (STRPTR)"mmu.library")
               ? OpenLibrary((STRPTR)"mmu.library", 43) : NULL;
    Permit();
    if (!mm_MMUBase)
        return;
    ctx[0] = mm_DefaultContext();
    ctx[1] = ctx[0] ? mm_SuperContext(ctx[0]) : NULL;
    ctx[2] = NULL;
    if (ctx[0] && ctx[1]) {
        mm_LockMMUContext(ctx[0]);
        mm_LockMMUContext(ctx[1]);
        /* both ends as we expect them, or somebody else's setting stays */
        for (c = 0; c < 4; c++) {
            ULONG at = (c & 1) ? base + size - 0x2000 : base;
            ULONG p = mm_GetPropertiesA(ctx[c >> 1], at, (struct TagItem *)done);
            if ((p & (MM_MMU_BAD | bit)) || !(p & MM_MAPP_CACHEINHIBIT))
                ours = FALSE;
        }
        if (ours) {
            for (c = 0; c < 2; c++)
                ok &= mm_SetPropertiesA(ctx[c], bit, bit, base, size,
                                        (struct TagItem *)done) != 0;
            if (!ok)                    /* refused half way: all precise again */
                for (c = 0; c < 2; c++)
                    mm_SetPropertiesA(ctx[c], 0, bit, base, size, (struct TagItem *)done);
            mm_RebuildTreesA(ctx);
        }
        mm_UnlockMMUContext(ctx[1]);
        mm_UnlockMMUContext(ctx[0]);
    }
    CloseLibrary(mm_MMUBase);
    mm_MMUBase = NULL;
}

static void zz_Shutdown(struct PrismBoard *b)
{
    zz_SetSwitch(b, FALSE);
}

BOOL ZZ9000_Probe(struct PrismBoard *b)
{
    struct ConfigDev *cd;
    struct ZZPriv *p = &zzpriv;
    UWORD fw, caps, vmode;

    /* one PrismD does not drive yet (a second copy of this driver drives a
     * second board) */
    p->z3 = TRUE;
    if (!(cd = driver_find(NULL, ZZ_MFR, ZZ_PROD_Z3))) {
        p->z3 = FALSE;
        if (!(cd = driver_find(NULL, ZZ_MFR, ZZ_PROD_Z2)))
            return FALSE;
    }

    b->name      = p->z3 ? "ZZ9000 (Zorro III)" : "ZZ9000 (Zorro II)";
    b->configDev = cd;
    b->regs      = (volatile UBYTE *)cd->cd_BoardAddr;
    b->vram      = (UBYTE *)cd->cd_BoardAddr + VRAM_OFFSET;
    /* Firmware before 2.9.0 captures native video into card memory at
     * CAPTURE_OFFSET, inside the range the stock driver hands to P96 (it
     * trusts P96 to fill from the bottom). Prism pages bitmaps anywhere in
     * its VRAM, so there it stops short of the capture buffer: 13.9 MB.
     * From 2.9.0 the firmware keeps the capture in its own heap above the
     * GFXData mailbox and no longer uses the capture pan as an address, so
     * everything below the mailbox is VRAM: 49.9 MB. */
    b->vramSize  = p->z3 ? VRAM_LIMIT : cd->cd_BoardSize - 0x40000;
    if (b->vramSize > VRAM_LIMIT)
        b->vramSize = VRAM_LIMIT;
    b->formats   = PF_BIT(PF_CLUT8) | PF_BIT(PF_RGB565BE) |
                   PF_BIT(PF_RGB555BE) | PF_BIT(PF_BGRA32);
    b->flags     = 0;
    b->maxWidth  = 2560;
    b->maxHeight = 1440;
    b->priv      = p;
    p->gfxdata   = (UBYTE *)cd->cd_BoardAddr + GFXDATA_OFFSET;

    fw = R16(b, REG_FW_VERSION);
    if (fw == 0 || fw == 0xffff)
        return FALSE;            /* bad bus */
    /* 2.0 and up (BlitterStudio), or XACP's 1.19 and up; MNT's own 1.x
     * releases below that were never tried */
    if (fw < 0x0200 && (fw >> 8 != 1 || fw < FW_XACP_MIN))
        return FALSE;
    if (fw < 0x0200)
        b->name = p->z3 ? "ZZ9000 (Zorro III, XACP)" : "ZZ9000 (Zorro II, XACP)";
    if (p->z3 && fw >= FW_CAPTURE_HEAP)
        b->vramSize = GFXDATA_OFFSET - VRAM_OFFSET;
    /* 2.9.0 reserves 1 MB of template scratch there; before, only what the
     * text templates have always used is known to be free */
    p->stageMax = fw >= FW_CAPTURE_HEAP ? STAGE_MAX_2_9 : TEMPLATE_MAX;
    /* P2D's own block, the top P2D_BLOCK of VRAM: the colour table stays
     * there between blits and is rewritten only where it changed (midwan,
     * 2026-12-05: the 1 KB table is ~100 us of a 64x32 P2D). Blits that
     * don't fit still stage at TEMPLATE_OFFSET with the whole table. */
    p->p2dOff = 0;
    p->p2dValid = FALSE;
    if (p->z3 && b->vramSize > 8 * P2D_BLOCK) {
        b->vramSize -= P2D_BLOCK;
        p->p2dOff = b->vramSize;
    }

    /* Where the pan has to point to show native video (as ZZ9000.card
     * 2.13 does it): the centred 1080p profiles, and 800x600 on firmware
     * that doesn't place the capture itself, use the old origin. Reads
     * only: the capture mode itself stays what ZZ9000.CFG made it. */
    caps = R16(b, REG_FW_CAPS);
    p->customCaps = (caps & CAP_CUSTOM_MODE) != 0;
    /* Until a mode is set the monitor is taken to show the Amiga's video:
     * at PrismD's start nothing else drives the card, and a refused custom
     * mode then puts the capture back. PrismTest, borrowing the card from
     * Picasso96, gets the Amiga's video back that way too, as it does at
     * the end of every run (setSwitch FALSE). */
    p->capture = TRUE;
    W16(b, REG_CFG_KEY, CFG_KEY_VCAP_MODE);
    vmode = R16(b, REG_CFG_KEY);
    if (!R16(b, REG_CFG_PRESENT))
        vmode = VMODE_800x600;
    if (vmode == VMODE_1080P_60 || vmode == VMODE_1080P_50 || vmode == VMODE_1080P_SYNC ||
        (vmode != VMODE_720x576 && !(caps & CAP_SCANOUT_ORIGIN)))
        p->capOffset = CAPTURE_OFF_OLD;
    else
        p->capOffset = CAPTURE_OFFSET;
    /* masked P2D: key 41 present with layout 1 (docs/p2d-mask.md in the
     * firmware); older firmware reports it absent and ignores the opcode */
    p->p2dMask = FALSE;
    if (p->z3 && fw >= FW_CAPTURE_HEAP) {
        UWORD lay;
        W16(b, REG_CFG_KEY, CFG_KEY_P2D_MASK);
        lay = R16(b, REG_CFG_KEY);
        p->p2dMask = R16(b, REG_CFG_PRESENT) && lay == 1;
    }

    b->setMode         = zz_SetMode;
    b->checkMode       = zz_CheckMode;
    b->setDisplayStart = zz_SetDisplayStart;
    b->setSplit        = zz_SetSplit;
    b->setPalette      = zz_SetPalette;
    if (fw >= 0x0200) {                   /* XACP has card features 0-2 only */
        b->overlaySet  = zz_OverlaySet;   /* refused by a firmware without the op */
        b->overlayOff  = zz_OverlayOff;
    }
    if (fw >= 0x0207)                     /* DPMS: the monitor sleeps (else PrismD shows black) */
        b->setPower    = zz_SetPower;
    b->setGamma        = zz_SetGamma;     /* refused without the firmware's LUT */
    b->cursorW         = ZZ_CURSOR_W;     /* a bigger pointer goes to the software one */
    b->cursorH         = ZZ_CURSOR_H;
    b->setSwitch       = zz_SetSwitch;
    b->waitVBlank      = zz_WaitVBlank;
    b->shutdown        = zz_Shutdown;
    if (p->z3) {
        b->ops         = &zz_ops;
        b->flags       = PBF_BLIT_32 | PBF_HW_CURSOR;
        b->fillRect    = zz_FillRect;
        b->copyRect    = zz_CopyRect;
        b->copyBetween = zz_CopyBetween;
        b->expandRect  = zz_ExpandRect;
        b->drawLine    = zz_DrawLine;
        b->cursorImage = zz_CursorImage;
        b->cursorShow  = zz_CursorShow;
        b->cursorMove  = zz_CursorMove;
    }
    b->saveState       = zz_SaveState;
    b->restoreState    = zz_RestoreState;
    zz_cache_mode(b);
    return TRUE;
}

/* ---- as a loadable module (driver_module.c) --------------------------- */
#ifdef PRISM_DRIVER_MODULE
#include "driver_module.h"
BOOL driver_probe(struct PrismBoard *b, const struct PrismDriverConfig *config)
{
    return ZZ9000_Probe(b);
}
void driver_retain(void)
{
}
#endif
