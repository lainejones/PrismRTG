/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * drv_s3trio.c - S3 Trio64 (86C764) PCI card behind an Amiga PCI bridge,
 * found through openpci.library.
 *
 * EMULATION ONLY so far: it has run on WinUAE's Prometheus bridge with its
 * "Trio64 [PCI]" card and on no real card. Built with the other drivers,
 * not in the package.
 *
 * Written from docs/s3-trio64-hw.md (section numbers below refer to it).
 *
 * What the card is to this driver:
 *   - a PCI device 5333:8811 with one memory BAR (the linear frame buffer)
 *     and the VGA ports in the bridge's I/O space; openpci.library says
 *     where the 68k sees both
 *   - classic VGA registers plus the S3 extensions for the mode, the
 *     chip's own PLL for the pixel clock, a 6-bit palette DAC
 *   - pixels in PC byte order: 8-bit, 15/16-bit little-endian, 32-bit
 *     B,G,R,x
 *
 * Only I/O ports and the frame buffer are used. The chip's enhanced
 * registers in the old VGA memory window ($A8000), which the bridges do
 * not all pass on, are not: the drawing engine is driven through its
 * 8514-style I/O ports instead (fills and copies; §8). No sprite yet.
 */
#include <exec/types.h>
#include <exec/libraries.h>
#include <utility/tagitem.h>
#include <proto/exec.h>
#include <inline/macros.h>
#include <stdio.h>
#include <string.h>
#include "boardops.h"
#ifdef PRISM_DRIVER_MODULE
#include "driver_module.h"
#endif

/* ---- openpci.library (§1): the few calls used, by their published
 * vector offsets and registers (openpci.fd) ------------------------------ */
static struct Library *OpenPciBase;

#define PRM_Vendor         0x6EDA0000UL
#define PRM_Device         0x6EDA0001UL
#define PRM_Revision       0x6EDA0002UL
#define PRM_BoardOwner     0x6EDA0005UL
#define PRM_LegacyIOSpace  0x6EDA000EUL
#define PRM_MemoryAddr0    0x6EDA0010UL
#define PRM_MemorySize0    0x6EDA0020UL

#define pci_read_config_word(reg, dev) \
    LP2(0x72, UWORD, pci_read_config_word, UBYTE, reg, d0, APTR, dev, a0, , OpenPciBase)
#define pci_write_config_word(reg, val, dev) \
    LP3(0x84, ULONG, pci_write_config_word, UBYTE, reg, d0, UWORD, val, d1, APTR, dev, a0, , OpenPciBase)
#define pci_obtain_card(dev) \
    LP1(0xba, BOOL, pci_obtain_card, APTR, dev, a0, , OpenPciBase)
#define pci_release_card(dev) \
    LP1NR(0xc0, pci_release_card, APTR, dev, a0, , OpenPciBase)
#define FindBoardA(prev, tags) \
    LP2(0xcc, APTR, FindBoardA, APTR, prev, a0, struct TagItem *, tags, a1, , OpenPciBase)
#define GetBoardAttrsA(dev, tags) \
    LP2(0xd2, ULONG, GetBoardAttrsA, APTR, dev, a0, struct TagItem *, tags, a1, , OpenPciBase)
#define OPENPCI_LAST_LVO   0xd8             /* SetBoardAttrsA: release 3 and up */

#define PCI_VENDOR_S3      0x5333
#define PCI_DEVICE_TRIO64  0x8811           /* Trio32/64 (and 64V+ by revision) */
#define PCI_COMMAND        0x04
#define PCI_CMD_IO         0x0001
#define PCI_CMD_MEM        0x0002

/* ---- VGA ports (offsets in the bridge's I/O space, §2) ---------------- */
#define ATTR_W     0x3c0
#define MISC_W     0x3c2
#define VSE        0x3c3            /* video subsystem enable             */
#define SEQ_I      0x3c4
#define SEQ_D      0x3c5
#define DAC_MASK   0x3c6
#define DAC_WI     0x3c8
#define DAC_D      0x3c9
#define MISC_R     0x3cc
#define GRC_I      0x3ce
#define GRC_D      0x3cf
#define CRT_I      0x3d4
#define CRT_D      0x3d5
#define STATUS1    0x3da
#define ADVFUNC    0x4ae8           /* enhanced functions on/off (§3.6)   */

/* the drawing engine's ports (§8): 16-bit registers, written a byte at a
 * time, low byte first, so the bridge's byte order does not matter */
#define GE_CUR_Y   0x82e8
#define GE_CUR_X   0x86e8
#define GE_DEST_Y  0x8ae8
#define GE_DEST_X  0x8ee8
#define GE_MAJ_CNT 0x96e8           /* width - 1                          */
#define GE_STAT    0x9ae8           /* read: +1 bit 1 = busy              */
#define GE_CMD     0x9ae8           /* write: starts on the high byte     */
#define GE_FRGD    0xa6e8           /* foreground colour                  */
#define GE_WRTMASK 0xaae8
#define GE_FMIX    0xbae8           /* foreground mix                     */
#define GE_MULTI   0xbee8           /* indexed: bits 15-12 the register   */
#define GM_MIN_CNT 0x0000           /* height - 1                         */
#define GM_SCIS_T  0x1000
#define GM_SCIS_L  0x2000
#define GM_SCIS_B  0x3000
#define GM_SCIS_R  0x4000
#define GM_PIXCNTL 0xa000
#define GM_MISC2   0xd000
#define GM_MISC    0xe000
#define MIX_COLOUR 0x27             /* the foreground colour, as it is    */
#define MIX_VRAM   0x67             /* display memory, as it is           */
#define CMD_FILL   0x4011           /* rectangle, draw, write             */
#define CMD_BLT    0xc011           /* BitBlt, draw, write                */
#define CMD_XPOS   0x0020
#define CMD_YPOS   0x0080
#define GE_MAX     4095             /* 12-bit coordinates                 */

#define XTAL_KHZ   14318
#define VCO_MIN    35000            /* PLL limits (§4)                    */
#define VCO_MAX    240000
#define PLL_HALVE  24500            /* below this the PLL runs at twice the
                                       clock and SR15 bit 4 halves it      */

struct S3Priv {
    APTR   dev;               /* openpci's pci_dev                         */
    BOOL   obtained;
    BOOL   awake;             /* the chip has had its one-time set-up      */
    UBYTE  bpp;               /* bytes per pixel of the mode               */
    ULONG  panOffset;         /* display start, bytes                      */
    UBYTE  power;             /* setPower level                            */
    ULONG  gePitch;           /* the engine's row length, bytes (0: not set) */
    UBYTE  geBpp;             /* and its bytes per pixel                   */
    UBYTE  geMix;             /* the foreground mix it holds (0: unknown)  */
    char   name[40];
};
static struct S3Priv s3priv;

/* ---- register access ---------------------------------------------------- */

static inline void outb(struct PrismBoard *b, UWORD port, UBYTE v)
{
    *(volatile UBYTE *)(b->regs + port) = v;
}

static inline UBYTE inb(struct PrismBoard *b, UWORD port)
{
    return *(volatile UBYTE *)(b->regs + port);
}

static void wseq(struct PrismBoard *b, UBYTE i, UBYTE v) { outb(b, SEQ_I, i); outb(b, SEQ_D, v); }
static UBYTE rseq(struct PrismBoard *b, UBYTE i)         { outb(b, SEQ_I, i); return inb(b, SEQ_D); }
static void wcrt(struct PrismBoard *b, UBYTE i, UBYTE v) { outb(b, CRT_I, i); outb(b, CRT_D, v); }
static UBYTE rcrt(struct PrismBoard *b, UBYTE i)         { outb(b, CRT_I, i); return inb(b, CRT_D); }
static void wgrc(struct PrismBoard *b, UBYTE i, UBYTE v) { outb(b, GRC_I, i); outb(b, GRC_D, v); }

/* change the bits in `mask` only */
static void mcrt(struct PrismBoard *b, UBYTE i, UBYTE mask, UBYTE v)
{
    wcrt(b, i, (rcrt(b, i) & ~mask) | (v & mask));
}

static void mseq(struct PrismBoard *b, UBYTE i, UBYTE mask, UBYTE v)
{
    wseq(b, i, (rseq(b, i) & ~mask) | (v & mask));
}

/* The attribute controller shares one port for index and data; reading
 * STATUS1 resets its flip-flop to "index". */
static void wattr(struct PrismBoard *b, UBYTE i, UBYTE v)
{
    (void)inb(b, STATUS1);
    outb(b, ATTR_W, i);
    outb(b, ATTR_W, v);
}

static void attr_on(struct PrismBoard *b)
{
    (void)inb(b, STATUS1);
    outb(b, ATTR_W, 0x20);              /* PAS: the palette drives the screen */
}

/* Open the chip's registers (§3.1). Nothing has run the card's BIOS on an
 * Amiga, so this is also what brings a cold card to life: enable the video
 * subsystem, put the CRTC at $3Dx, unlock the S3 register groups. */
static void s3_unlock(struct PrismBoard *b)
{
    outb(b, VSE, 0x01);
    outb(b, MISC_W, inb(b, MISC_R) | 0x03);     /* colour I/O ($3Dx), RAM on */
    wcrt(b, 0x38, 0x48);                        /* CR2D-CR3F                 */
    wcrt(b, 0x39, 0xa5);                        /* CR40-CRFF                 */
    wseq(b, 0x08, 0x06);                        /* SR9-SR1C                  */
}

/* One-time set-up of everything a mode does not change (§3.2): linear
 * frame buffer on, enhanced register access, the chip's memory and FIFO
 * settings. The frame buffer's position (CR59/CR5A) is the PCI BAR, which
 * openpci.library has set; it is not touched. */
static void s3_wake(struct PrismBoard *b)
{
    struct S3Priv *p = b->priv;

    s3_unlock(b);
    if (p->awake)
        return;
    wseq(b, 0x01, 0x21);                /* screen off                       */
    mcrt(b, 0x11, 0x80, 0x00);          /* CR0-CR7 writable                 */
    wcrt(b, 0x31, 0x08);                /* enhanced memory mapping          */
    wcrt(b, 0x32, 0x00);
    wcrt(b, 0x35, 0x00);                /* bank 0                           */
    wcrt(b, 0x6a, 0x00);
    wcrt(b, 0x53, 0x00);                /* no memory-mapped I/O             */
    wcrt(b, 0x58, 0x13);                /* linear addressing, largest window */
    mcrt(b, 0x40, 0x01, 0x01);          /* enhanced register access ...     */
    outb(b, ADVFUNC, inb(b, ADVFUNC) | 0x01);   /* ... and enhanced functions */
    wcrt(b, 0x45, 0x00);                /* sprite off                       */
    wcrt(b, 0x55, 0x00);
    wcrt(b, 0x56, 0x00);                /* syncs driven                     */
    mcrt(b, 0x54, 0xfc, 0x18);          /* FIFO thresholds                  */
    wcrt(b, 0x60, 0xff);
    wseq(b, 0x0a, 0x40);                /* 2 MCLK memory writes (FPM RAM)   */
    wseq(b, 0x0d, 0x00);                /* syncs normal, feature connector off */
    wseq(b, 0x14, 0x00);
    wseq(b, 0x18, 0x40);                /* 1 DCLK palette write cycle       */
    p->awake = TRUE;
}

/* ---- timings ------------------------------------------------------------ */

struct S3Timing {
    UWORD w, h;
    UBYTE hz;                        /* vertical refresh                 */
    ULONG khz;                       /* pixel clock                      */
    UWORD hss, hse, ht;              /* h sync start/end, total (pixels)  */
    UWORD vss, vse, vt;              /* v sync start/end, total (lines)   */
    UBYTE hpos, vpos;                /* sync polarity, 1 = positive       */
    UBYTE dbl;                       /* low resolution: every line shown
                                        twice at half the pixel clock     */
};

/* VESA / VGA standard timings. The first entry for a size is its default
 * (refresh 0); the others are picked by PrismPrefs' refresh setting. */
static const struct S3Timing s3_timings[] = {
    {  640, 480, 60, 25175,  656,  752,  800,  490,  492,  525, 0, 0 },
    {  640, 480, 72, 31500,  664,  704,  832,  489,  492,  520, 0, 0 },
    {  640, 480, 75, 31500,  656,  720,  840,  481,  484,  500, 0, 0 },
    {  640, 400, 70, 25175,  656,  752,  800,  412,  414,  449, 0, 1 },
    /* 320x200 and 320x240: the 640x400 / 640x480 signal with half the
     * pixels a line and every line scanned twice (CR9 bit 7) */
    {  320, 200, 70, 12588,  328,  376,  400,  412,  414,  449, 0, 1, 1 },
    {  320, 240, 60, 12588,  328,  376,  400,  490,  492,  525, 0, 0, 1 },
    {  800, 600, 60, 40000,  840,  968, 1056,  601,  605,  628, 1, 1 },
    {  800, 600, 72, 50000,  856,  976, 1040,  637,  643,  666, 1, 1 },
    {  800, 600, 75, 49500,  816,  896, 1056,  601,  604,  625, 1, 1 },
    { 1024, 768, 60, 65000, 1048, 1184, 1344,  771,  777,  806, 0, 0 },
    { 1024, 768, 70, 75000, 1048, 1184, 1328,  771,  777,  806, 0, 0 },
    { 1024, 768, 75, 78750, 1040, 1136, 1312,  769,  772,  800, 1, 1 },
};

/* Pixel clock limits per bytes/pixel (§4): 80 MHz with one pixel a clock
 * at 8, 15 and 16 bits, 50 MHz at 32 bits. (Above 80 MHz the chip shows
 * 8-bit pixels two a clock; that mode is not used yet, so 1280x1024 is
 * not offered.) */
static ULONG max_khz(UBYTE bpp)
{
    return bpp == 4 ? 50000 : 80000;
}

/* Closest DCLK = XTAL * (M+2) / ((N+2) << R) with the VCO, XTAL * (M+2) /
 * (N+2), inside its window. Returns SR12 (R << 5 | N) and SR13 (M). */
static void s3_clock(ULONG khz, UBYTE *sr12, UBYTE *sr13)
{
    ULONG best = 0xffffffff;
    UWORD n, r;

    *sr12 = 0x65; *sr13 = 0x60;         /* 25.057 MHz fallback            */
    for (r = 0; r < 4; r++) {
        ULONG vco = khz << r;
        if (vco < VCO_MIN || vco > VCO_MAX)
            continue;
        for (n = 1; n <= 31; n++) {
            ULONG mm = (vco * (n + 2) + XTAL_KHZ / 2) / XTAL_KHZ;   /* M + 2 */
            ULONG f, err;
            if (mm < 3 || mm > 129)
                continue;
            f = (XTAL_KHZ * mm) / (n + 2);
            if (f < VCO_MIN || f > VCO_MAX)
                continue;
            err = f > vco ? f - vco : vco - f;
            /* compare at the VCO, scaled to this R: the same relative error */
            err <<= (3 - r);
            if (err < best) {
                best = err;
                *sr12 = (r << 5) | n;
                *sr13 = mm - 2;
            }
        }
    }
}

/* A size or rate the table does not have (PrismPrefs' custom sizes, an
 * unlisted refresh): the VESA Generalized Timing Formula, as the Cirrus
 * driver makes them (drv_picasso2.c). The CRTC fields set the limits. */
static const struct S3Timing *s3_gtf(const struct PrismMode *m, struct S3Timing *t)
{
    ULONG hz = m->refresh ? m->refresh : 60, w = m->width, h = m->height;
    ULONG hperiod, vsbp, vtotal, duty10, hblank, htotal, hsync, hfront;

    if (w < 320 || w > 1600 || (w & 7) || h < 200 || h > 1200 || hz < 50 || hz > 100)
        return NULL;
    hperiod = (1000000000UL / hz - 550000UL) / (h + 1);    /* a line, in ns */
    vsbp = (550000UL + hperiod / 2) / hperiod;               /* sync + back porch, lines */
    if (vsbp < 4)
        vsbp = 4;
    vtotal = h + 1 + vsbp;
    duty10 = 300 - (3 * hperiod) / 1000;                     /* blanking share, tenths of a percent */
    if (duty10 < 100)
        duty10 = 100;
    hblank = (w * duty10 / (1000 - duty10) + 8) / 16 * 16;
    htotal = w + hblank;
    hsync = ((htotal * 8 / 100) + 4) / 8 * 8;
    if (hblank / 2 < hsync + 8)          /* small modes: no room for the sync in the blanking */
        return NULL;
    hfront = hblank / 2 - hsync;
    if (vtotal > 2040 || htotal > 2040)
        return NULL;
    memset(t, 0, sizeof(*t));
    t->w = w;  t->h = h;  t->hz = hz;
    t->khz = htotal * 1000000UL / hperiod;
    t->hss = w + hfront;  t->hse = t->hss + hsync;  t->ht = htotal;
    t->vss = h + 1;       t->vse = h + 4;           t->vt = vtotal;
    t->hpos = 0;          t->vpos = 1;
    return t;
}

/* Validate a mode without touching the hardware: fills m->bytesPerRow and
 * returns the timing and the bytes per pixel. */
static const struct S3Timing *s3_check(struct PrismBoard *b, struct PrismMode *m,
                                       UBYTE *bppOut, struct S3Timing *scratch)
{
    const struct S3Timing *t = NULL;
    ULONG pitch;
    UWORD i;
    UBYTE bpp;

    if (!(b->formats & PF_BIT(m->format)) || !(bpp = board_bpp(m->format)))
        return NULL;
    for (i = 0; i < sizeof(s3_timings) / sizeof(s3_timings[0]); i++)
        if (s3_timings[i].w == m->width && s3_timings[i].h == m->height &&
            (!m->refresh || s3_timings[i].hz == m->refresh)) {
            t = &s3_timings[i];
            break;
        }
    if (!t)
        t = s3_gtf(m, scratch);      /* the caller's: checkMode runs without the lock */
    if (!t)
        return NULL;
    if (t->khz > max_khz(bpp))
        return NULL;
    /* 15/16 bits: the horizontal counters run at twice the values (§3.4),
     * and a line's total has 9 bits of 8-pixel cells */
    if ((ULONG)t->ht * (bpp == 2 ? 2 : 1) > 0x1ff * 8)
        return NULL;
    /* the row length goes to the CRTC in 8-byte units, 10 bits of them; an
     * oversized (autoscroll) screen is stepped by its own pitch */
    if (m->pitchPixels && m->pitchPixels < m->width)
        return NULL;
    pitch = (ULONG)(m->pitchPixels ? m->pitchPixels : m->width) * bpp;
    if ((pitch & 7) || pitch >= 0x400 * 8)
        return NULL;
    if (pitch * m->height > b->vramSize)
        return NULL;
    m->bytesPerRow = pitch;
    m->refresh = t->hz;
    *bppOut = bpp;
    return t;
}

static BOOL s3_CheckMode(struct PrismBoard *b, struct PrismMode *m)
{
    UBYTE bpp;
    struct S3Timing scratch;
    return s3_check(b, m, &bpp, &scratch) != NULL;
}

/* §3.3, §3.4: the VGA CRTC with the S3 overflow bits in CR5D / CR5E.
 * Horizontal values are in 8-pixel cells, times `hmul`; vertical in lines. */
static void write_crtc(struct PrismBoard *b, const struct S3Timing *t, UBYTE hmul, ULONG pitch8)
{
    UWORD ht, hd, hs, he, hbs, hbe, fifo, vt, vd, vs, ve, vbs, vbe;
    UBYTE x;

    ht  = t->ht / 8 * hmul - 5;       hd  = t->w / 8 * hmul - 1;
    hs  = t->hss / 8 * hmul;          he  = t->hse / 8 * hmul;
    hbs = hd + 1;                     hbe = t->ht / 8 * hmul - 1;
    fifo = (ht + hs + 1) / 2;         /* where the display FIFO starts fetching */
    if (fifo <= hs)
        fifo = hs + 1;
    vt  = t->vt - 2;                  vd  = (t->dbl ? t->h * 2 : t->h) - 1;
    vs  = t->vss;                     ve  = t->vse;
    vbs = vd + 1;                     vbe = t->vt - 1;

    mcrt(b, 0x11, 0x80, 0x00);                    /* unprotect CR0-7      */
    wcrt(b, 0x00, ht);
    wcrt(b, 0x01, hd);
    wcrt(b, 0x02, hbs);
    wcrt(b, 0x03, 0x80 | (hbe & 0x1f));
    wcrt(b, 0x04, hs);
    wcrt(b, 0x05, ((hbe & 0x20) << 2) | (he & 0x1f));
    wcrt(b, 0x06, vt & 0xff);
    wcrt(b, 0x07, ((vt >> 8) & 0x01) | ((vd >> 7) & 0x02) | ((vs >> 6) & 0x04) |
                  ((vbs >> 5) & 0x08) | 0x10 | ((vt >> 4) & 0x20) |
                  ((vd >> 3) & 0x40) | ((vs >> 2) & 0x80));
    wcrt(b, 0x08, 0x00);
    wcrt(b, 0x09, 0x40 | ((vbs >> 4) & 0x20) | (t->dbl ? 0x80 : 0));
    wcrt(b, 0x0a, 0x20);                          /* text cursor off      */
    wcrt(b, 0x0b, 0x00);
    wcrt(b, 0x0e, 0x00);
    wcrt(b, 0x0f, 0x00);
    wcrt(b, 0x10, vs & 0xff);
    wcrt(b, 0x11, 0x20 | (ve & 0x0f));            /* vint off, unprotected */
    wcrt(b, 0x12, vd & 0xff);
    wcrt(b, 0x13, pitch8 & 0xff);
    wcrt(b, 0x14, 0x40);
    wcrt(b, 0x15, vbs & 0xff);
    wcrt(b, 0x16, vbe & 0xff);
    wcrt(b, 0x17, 0xc3);
    wcrt(b, 0x18, 0xff);                          /* line compare: never  */

    wcrt(b, 0x3b, fifo & 0xff);
    wcrt(b, 0x3c, (ht + 5) / 2);                  /* interlace retrace (unused) */
    wcrt(b, 0x42, 0x00);                          /* not interlaced       */
    /* CR5D: bit 8 of total, display end, blank start, sync start and the
     * FIFO position; a blank longer than 64 cells and a sync longer than
     * 32 (their end fields are 6 and 5 bits) */
    x = ((ht >> 8) & 0x01) | ((hd >> 7) & 0x02) | ((hbs >> 6) & 0x04) |
        ((hs >> 4) & 0x10) | ((fifo >> 2) & 0x40);
    if (hbe - hbs >= 64)
        x |= 0x08;
    if (he - hs >= 32)
        x |= 0x20;
    wcrt(b, 0x5d, x);
    /* CR5E: bit 10 of the vertical values; line compare bit 10 stays set */
    wcrt(b, 0x5e, ((vt >> 10) & 0x01) | ((vd >> 9) & 0x02) | ((vbs >> 8) & 0x04) |
                  ((vs >> 6) & 0x10) | 0x40);
    /* row length bits 9-8 (CR51 bits 5-4); its other bits are the old
     * display start and bank bits, kept 0 */
    wcrt(b, 0x51, (pitch8 >> 4) & 0x30);
    mcrt(b, 0x43, 0x84, 0x00);                    /* no counter doubling, no old pitch bit */
}

static void s3_ApplyStart(struct PrismBoard *b, ULONG off)
{
    ULONG a = off >> 2;                  /* the CRTC counts in 4-byte units (§3.5) */
    wcrt(b, 0x69, (a >> 16) & 0x0f);
    wcrt(b, 0x0c, (a >> 8) & 0xff);
    wcrt(b, 0x0d, a & 0xff);
}

static BOOL s3_SetMode(struct PrismBoard *b, struct PrismMode *m)
{
    struct S3Priv *p = b->priv;
    const struct S3Timing *t;
    struct S3Timing scratch;
    UBYTE bpp, sr12, sr13, sr15, cr67, i;
    ULONG khz;

    /* No printf here: a mode set runs in whoever called LoadView. */
    if (!(t = s3_check(b, m, &bpp, &scratch)))
        return FALSE;
    p->bpp = bpp;

    s3_wake(b);
    wseq(b, 0x01, 0x21);                          /* screen off           */
    wseq(b, 0x00, 0x01);                          /* synchronous reset    */
    /* colour I/O, RAM on, the PLL's clock (bits 3-2 = 11), sync polarity
     * (1 = negative) */
    outb(b, MISC_W, 0x2f | (t->hpos ? 0 : 0x40) | (t->vpos ? 0 : 0x80));
    wseq(b, 0x02, 0x0f);
    wseq(b, 0x03, 0x00);
    wseq(b, 0x04, 0x0e);                          /* chain-4, ext memory  */
    wseq(b, 0x00, 0x03);                          /* run                  */

    /* §4: the pixel clock. Below PLL_HALVE the PLL runs at twice the rate
     * and SR15 bit 4 halves it. New values load with SR15 bit 1 set and a
     * pulse on bit 5. */
    khz = t->khz;
    sr15 = rseq(b, 0x15) & ~0x33;
    if (khz < PLL_HALVE) {
        khz *= 2;
        sr15 |= 0x10;
    }
    s3_clock(khz, &sr12, &sr13);
    wseq(b, 0x12, sr12);
    wseq(b, 0x13, sr13);
    wseq(b, 0x15, sr15);
    wseq(b, 0x15, sr15 | 0x02);
    wseq(b, 0x15, sr15 | 0x22);
    wseq(b, 0x15, sr15 | 0x02);
    mseq(b, 0x18, 0x80, 0x00);                    /* one pixel a clock    */

    /* §3.4: 15- and 16-bit pixels take the horizontal counters at twice
     * the values */
    write_crtc(b, t, bpp == 2 ? 2 : 1, m->bytesPerRow >> 3);

    wcrt(b, 0x31, 0x08);                          /* enhanced mapping; old start bits 0 */
    wcrt(b, 0x33, bpp == 1 ? 0x22 : 0x02);        /* 8-bit: blank the whole border */
    wcrt(b, 0x34, 0x10);                          /* FIFO fetch position from CR3B */
    wcrt(b, 0x3a, 0x35);                          /* 256 colours and up, enhanced */
    /* pixel length (CR50 bits 5-4) and the colour mode (CR67 bits 7-4) */
    switch (m->format) {
    case PF_RGB555LE: cr67 = 0x30; break;
    case PF_RGB565LE: cr67 = 0x50; break;
    case PF_BGRA32:   cr67 = 0xd0; break;
    default:          cr67 = 0x00; break;
    }
    mcrt(b, 0x50, 0x30, (bpp - 1) << 4);
    wcrt(b, 0x67, cr67);

    wgrc(b, 0x00, 0x00);
    wgrc(b, 0x01, 0x00);
    wgrc(b, 0x02, 0x00);
    wgrc(b, 0x03, 0x00);
    wgrc(b, 0x04, 0x00);
    wgrc(b, 0x05, 0x40);                          /* 256-colour shift     */
    wgrc(b, 0x06, 0x01);                          /* graphics             */
    wgrc(b, 0x07, 0x0f);
    wgrc(b, 0x08, 0xff);

    for (i = 0; i < 16; i++)
        wattr(b, i, i);
    wattr(b, 0x10, 0x41);                         /* graphics, 8-bit pixels */
    wattr(b, 0x11, 0x00);
    wattr(b, 0x12, 0x0f);
    wattr(b, 0x13, 0x00);
    wattr(b, 0x14, 0x00);
    attr_on(b);
    outb(b, DAC_MASK, 0xff);

    p->gePitch = 0;                               /* the engine is set up again at its next use */
    s3_ApplyStart(b, p->panOffset);
    p->power = 0;
    wseq(b, 0x0d, rseq(b, 0x0d) & 0x0f);          /* syncs running        */
    wseq(b, 0x01, 0x01);                          /* screen on            */
    return TRUE;
}

/* ---- the drawing engine (§8) -------------------------------------------
 *
 * An 8514-style engine: rectangles in x, y on a bitmap whose width is one
 * of a few fixed sizes (CR50), pixel size from CR50 too. A PrismSurface is
 * a VRAM offset and a pitch, so a surface is drawn into when its pitch is
 * one of those widths and its start falls on a pixel the 12-bit
 * coordinates reach; everything else is declined and drawn on the CPU.
 * Every operation returns with the engine idle.
 */
static inline void ge_w(struct PrismBoard *b, UWORD port, UWORD v)
{
    outb(b, port, v & 0xff);
    outb(b, port + 1, v >> 8);
}

/* FALSE: the engine never came back - PrismD stops using it */
static BOOL ge_idle(struct PrismBoard *b)
{
    ULONG n;
    for (n = 0; n < 2000000; n++)
        if (!(inb(b, GE_STAT + 1) & 0x02))
            return TRUE;
    b->flags |= PBF_ACCEL_BROKEN;
    return FALSE;
}

/* Not once the engine is given up on: on a bridge that does not pass its
 * ports on, the status reads busy for ever, and every call would sit out
 * the whole timeout. */
static void s3_WaitBlit(struct PrismBoard *b)
{
    if (((struct S3Priv *)b->priv)->bpp && !(b->flags & PBF_ACCEL_BROKEN))
        ge_idle(b);
}

/* a pixel as the 68k stores it, to a colour register: the byte at the
 * lowest address is the chip's low byte. A 4-byte pixel goes in as two
 * 16-bit halves, low half first (GM_MISC written before resets which
 * half is next). */
static void ge_colour(struct PrismBoard *b, UWORD port, UBYTE bpp, ULONG c)
{
    if (bpp == 4) {
        outb(b, port, c >> 24);          outb(b, port + 1, (c >> 16) & 0xff);
        outb(b, port, (c >> 8) & 0xff);  outb(b, port + 1, c & 0xff);
    } else if (bpp == 2) {
        outb(b, port, (c >> 8) & 0xff);  outb(b, port + 1, c & 0xff);
    } else {
        outb(b, port, c & 0xff);         outb(b, port + 1, 0);
    }
}

/* Point the engine at bitmaps of this row length and pixel size. FALSE:
 * not a width it has. */
static BOOL ge_format(struct PrismBoard *b, ULONG pitch, UBYTE bpp)
{
    struct S3Priv *p = b->priv;
    UBYTE w;

    if (p->gePitch == pitch && p->geBpp == bpp)
        return TRUE;
    if ((bpp != 1 && bpp != 2 && bpp != 4) || pitch % bpp)
        return FALSE;
    switch (pitch / bpp) {               /* CR50 bits 7, 6 and 0 */
    case 640:  w = 0x40; break;
    case 800:  w = 0x80; break;
    case 1024: w = 0x00; break;
    case 1152: w = 0x01; break;
    case 1280: w = 0xc0; break;
    case 1600: w = 0x81; break;
    default:   return FALSE;
    }
    mcrt(b, 0x50, 0xf1, w | ((bpp - 1) << 4));
    mcrt(b, 0x31, 0x02, 0x00);           /* not the 2048-wide map */
    ge_w(b, GE_MULTI, GM_MISC);          /* no colour compare, bases 0, low half next */
    ge_w(b, GE_MULTI, GM_MISC2);
    ge_w(b, GE_MULTI, GM_PIXCNTL);       /* always the foreground mix */
    ge_w(b, GE_MULTI, GM_SCIS_T);
    ge_w(b, GE_MULTI, GM_SCIS_L);
    ge_w(b, GE_MULTI, GM_SCIS_B | GE_MAX);
    ge_w(b, GE_MULTI, GM_SCIS_R | GE_MAX);
    ge_colour(b, GE_WRTMASK, bpp, 0xffffffff);
    p->gePitch = pitch;
    p->geBpp = bpp;
    p->geMix = 0;
    return TRUE;
}

/* Where a rectangle of a surface is for the engine. FALSE: not one it can
 * address (the surface's rows are not the engine's rows, or the rectangle
 * is past the coordinates' reach). */
static BOOL ge_origin(const struct PrismSurface *d, UWORD x, UWORD y, UWORD w, UWORD h,
                      ULONG *ox, ULONG *oy)
{
    ULONG rem;

    if (!(d->flags & PSF_VRAM) || !d->pitch || !d->bpp || !w || !h)
        return FALSE;
    rem = d->offset % d->pitch;
    if (rem % d->bpp)
        return FALSE;
    *ox = rem / d->bpp + x;
    *oy = d->offset / d->pitch + y;
    /* the rectangle stays inside one row of the engine's bitmap */
    return *ox + w <= d->pitch / d->bpp && *oy + h <= GE_MAX + 1;
}

static inline void ge_mix(struct PrismBoard *b, struct S3Priv *p, UBYTE mix)
{
    if (p->geMix != mix) {
        ge_w(b, GE_FMIX, mix);
        p->geMix = mix;
    }
}

static enum PrismResult s3_fill(struct PrismBoard *b, const struct PrismSurface *d,
                                UWORD x, UWORD y, UWORD w, UWORD h, ULONG colour)
{
    struct S3Priv *p = b->priv;
    ULONG ox, oy;

    if ((b->flags & PBF_ACCEL_BROKEN) || !ge_origin(d, x, y, w, h, &ox, &oy))
        return PR_DECLINED;
    if (!ge_idle(b))
        return PR_DECLINED;              /* nothing written */
    if (!ge_format(b, d->pitch, d->bpp))
        return PR_DECLINED;
    ge_mix(b, p, MIX_COLOUR);
    if (d->bpp == 4)
        ge_w(b, GE_MULTI, GM_MISC);
    ge_colour(b, GE_FRGD, d->bpp, colour);
    ge_w(b, GE_CUR_X, ox);
    ge_w(b, GE_CUR_Y, oy);
    ge_w(b, GE_MAJ_CNT, w - 1);
    ge_w(b, GE_MULTI, GM_MIN_CNT | (h - 1));
    ge_w(b, GE_CMD, CMD_FILL | CMD_XPOS | CMD_YPOS);
    /* an overwrite: PrismD can draw it again on the CPU */
    return ge_idle(b) ? PR_DONE : PR_FAILED;
}

static enum PrismResult s3_copy(struct PrismBoard *b, const struct PrismSurface *s,
                                const struct PrismSurface *d, UWORD sx, UWORD sy,
                                UWORD dx, UWORD dy, UWORD w, UWORD h)
{
    struct S3Priv *p = b->priv;
    ULONG sox, soy, dox, doy;
    UWORD cmd = CMD_BLT | CMD_XPOS | CMD_YPOS;

    if ((b->flags & PBF_ACCEL_BROKEN) || s->pitch != d->pitch || s->bpp != d->bpp ||
        !ge_origin(s, sx, sy, w, h, &sox, &soy) || !ge_origin(d, dx, dy, w, h, &dox, &doy))
        return PR_DECLINED;
    if (!ge_idle(b))
        return PR_DECLINED;
    if (!ge_format(b, d->pitch, d->bpp))
        return PR_DECLINED;
    /* both rectangles are in the engine's one bitmap now: when the
     * destination comes later in it, copy from the far end */
    if (doy > soy || (doy == soy && dox > sox)) {
        cmd = CMD_BLT;
        sox += w - 1;  dox += w - 1;
        soy += h - 1;  doy += h - 1;
    }
    ge_mix(b, p, MIX_VRAM);
    ge_w(b, GE_CUR_X, sox);
    ge_w(b, GE_CUR_Y, soy);
    ge_w(b, GE_DEST_X, dox);
    ge_w(b, GE_DEST_Y, doy);
    ge_w(b, GE_MAJ_CNT, w - 1);
    ge_w(b, GE_MULTI, GM_MIN_CNT | (h - 1));
    ge_w(b, GE_CMD, cmd);
    return ge_idle(b) ? PR_DONE : PR_FAILED;
}

static const struct PrismOps s3_ops = { .fill = s3_fill, .copy = s3_copy };

/* §3.5. May be called before the first mode set: then only remembered. */
static void s3_SetDisplayStart(struct PrismBoard *b, ULONG off)
{
    struct S3Priv *p = b->priv;
    p->panOffset = off;
    if (p->bpp)
        s3_ApplyStart(b, off);
}

/* §5: a 6-bit DAC */
static void s3_SetPalette(struct PrismBoard *b, UWORD first, UWORD count, const UBYTE *rgb)
{
    outb(b, DAC_WI, first);
    while (count--) {
        outb(b, DAC_D, rgb[0] >> 2);
        outb(b, DAC_D, rgb[1] >> 2);
        outb(b, DAC_D, rgb[2] >> 2);
        rgb += 3;
    }
}

/* STATUS1 bit 3 is set during vertical retrace. Bounded both ways, so a
 * card that is not scanning cannot hang the caller. */
static void s3_WaitVBlank(struct PrismBoard *b)
{
    ULONG n;
    for (n = 0; n < 200000 && (inb(b, STATUS1) & 0x08); n++) ;
    for (n = 0; n < 200000 && !(inb(b, STATUS1) & 0x08); n++) ;
}

/* §6: SR1 bit 5 blanks; SRD bits 5-4 hold HSYNC low, bits 7-6 VSYNC. */
static void s3_SetPower(struct PrismBoard *b, UBYTE level)
{
    static const UBYTE srd[5] = { 0x00, 0x00, 0x10, 0x40, 0x50 };
    struct S3Priv *p = b->priv;

    if (!p->bpp)
        return;
    if (level > 4)
        level = 4;
    wseq(b, 0x08, 0x06);
    mseq(b, 0x01, 0x20, level ? 0x20 : 0x00);
    mseq(b, 0x0d, 0xf0, srd[level]);
    p->power = level;
}

/* PrismD is quitting: picture off. */
static void s3_Shutdown(struct PrismBoard *b)
{
    struct S3Priv *p = b->priv;

    if (p->bpp) {
        wseq(b, 0x08, 0x06);
        mseq(b, 0x01, 0x20, 0x20);
        p->bpp = 0;
    }
}

/* The card goes back to whoever wants it next when the driver ends
 * (driver_retain), shut down or not: PrismTest ends without a shutdown. */
static void s3_Release(void)
{
    struct S3Priv *p = &s3priv;

    if (p->obtained) {
        pci_release_card(p->dev);
        p->obtained = FALSE;
    }
    if (OpenPciBase) {
        CloseLibrary(OpenPciBase);
        OpenPciBase = NULL;
    }
}

/* How much memory answers behind the frame buffer window (§7): the size
 * straps are the BIOS's to set, and no BIOS has run. A value written at
 * 1 MB or 2 MB that shows up at 0 (or does not read back) is the end. */
static ULONG s3_MemSize(struct PrismBoard *b, ULONG limit)
{
    volatile ULONG *v = (volatile ULONG *)b->vram;
    ULONG size;

    for (size = 0x100000; size < limit; size <<= 1) {
        volatile ULONG *q = (volatile ULONG *)(b->vram + size);
        v[0] = 0x50524953;
        *q = 0xa5c33c5a ^ size;
        if (v[0] != 0x50524953 || *q != (0xa5c33c5a ^ size))
            break;
    }
    v[0] = 0;
    return size;
}

static BOOL s3_probe(struct PrismBoard *b)
{
    struct S3Priv *p = &s3priv;
    struct TagItem find[] = {
        { PRM_Vendor, PCI_VENDOR_S3 }, { PRM_Device, PCI_DEVICE_TRIO64 }, { TAG_DONE, 0 } };
    ULONG revision = 0, mem = 0, memSize = 0, io = 0, owner = 0;
    struct TagItem attrs[] = {
        { PRM_Revision, (ULONG)&revision }, { PRM_MemoryAddr0, (ULONG)&mem },
        { PRM_MemorySize0, (ULONG)&memSize }, { PRM_LegacyIOSpace, (ULONG)&io },
        { PRM_BoardOwner, (ULONG)&owner }, { TAG_DONE, 0 } };
    APTR dev = NULL;
    UWORD cmd;

    if (!OpenPciBase && !(OpenPciBase = OpenLibrary("openpci.library", 0)))
        return FALSE;
    if (OpenPciBase->lib_NegSize < OPENPCI_LAST_LVO)     /* before FindBoardA */
        goto fail;
    /* the first Trio64 nobody has taken (Picasso96's own driver, say) */
    for (;;) {
        if (!(dev = FindBoardA(dev, find)))
            goto fail;
        owner = 0; mem = 0; io = 0; memSize = 0;
        GetBoardAttrsA(dev, attrs);
        if (!owner && mem && io && memSize >= 0x100000)
            break;
    }
    if (!pci_obtain_card(dev))
        goto fail;
    p->dev = dev;
    p->obtained = TRUE;

    /* the card must answer in both spaces */
    cmd = pci_read_config_word(PCI_COMMAND, dev);
    if ((cmd & (PCI_CMD_IO | PCI_CMD_MEM)) != (PCI_CMD_IO | PCI_CMD_MEM))
        pci_write_config_word(PCI_COMMAND, cmd | PCI_CMD_IO | PCI_CMD_MEM, dev);

    b->configDev = NULL;                 /* a PCI device has no autoconfig node */
    b->regs      = (volatile UBYTE *)io;
    b->vram      = (UBYTE *)mem;
    b->priv      = p;
    p->awake     = FALSE;
    p->bpp       = 0;
    p->panOffset = 0;
    p->gePitch   = 0;

    /* is the chip there behind the ports? (§2.1: CR2D $88, CR2E $11) */
    s3_unlock(b);
    if (rcrt(b, 0x2d) != 0x88 || rcrt(b, 0x2e) != 0x11) {
        printf("PrismD: S3 Trio64 at PCI: the chip does not answer at its VGA ports ($%08lx)\n", (unsigned long)io);
        goto fail;
    }
    s3_wake(b);
    wseq(b, 0x04, 0x0e);
    b->vramSize = s3_MemSize(b, memSize < 0x400000 ? memSize : 0x400000);

    sprintf(p->name, "S3 Trio64%s PCI", (revision & 0x40) ? "V+" : "");
    b->name      = p->name;
    /* pixels in PC byte order (§3.4) */
    b->formats   = PF_BIT(PF_CLUT8) | PF_BIT(PF_RGB565LE) | PF_BIT(PF_RGB555LE) | PF_BIT(PF_BGRA32);
    b->flags     = PBF_BLIT_32;
    b->ops       = &s3_ops;
    b->waitBlit  = s3_WaitBlit;
    b->maxWidth  = 1280;
    b->maxHeight = 1024;

    b->setMode         = s3_SetMode;
    b->checkMode       = s3_CheckMode;
    b->setDisplayStart = s3_SetDisplayStart;
    b->setPalette      = s3_SetPalette;
    b->waitVBlank      = s3_WaitVBlank;
    b->setPower        = s3_SetPower;
    b->shutdown        = s3_Shutdown;
    return TRUE;

fail:
    s3_Release();
    return FALSE;
}

#ifdef PRISM_DRIVER_MODULE
BOOL driver_probe(struct PrismBoard *b, const struct PrismDriverConfig *config)
{
    (void)config;
    return s3_probe(b);
}

void driver_retain(void)
{
    s3_Release();
}
#else
BOOL S3Trio_Probe(struct PrismBoard *b)
{
    return s3_probe(b);
}
#endif
