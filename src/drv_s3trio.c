/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * drv_s3trio.c - S3 Trio64 (86C764) and S3 ViRGE, ViRGE/DX and /GX
 * (86C325, 86C375, 86C385) PCI cards behind an Amiga PCI bridge, found
 * through openpci.library. Also the Phase 5 CyberVision 64, a Zorro III
 * board with a Trio64 (section 10).
 *
 * It has run on WinUAE's Prometheus bridge with its "Trio64 [PCI]" and
 * "Virge [PCI]" (86C325) cards, on Amiberry's CyberVision 64, and on two
 * real cards: a 4 MB ViRGE/DX (86C375) on a Firebird bridge (§9.5) and a
 * CyberVision 64 in an A4000/040. The /GX differences are written from
 * the X.org driver alone.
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
 * 8514-style I/O ports instead (fills, copies, lines and text; §8). The
 * Trio64's sprite is the pointer (section 5.1).
 *
 * The ViRGE (§9) is the same VGA core with another clock range, 32-bit
 * pixels only through its "streams" processor, and a drawing engine that
 * exists only as memory-mapped registers: the 64 MB of its BAR hold the
 * frame buffer at 0 and the registers at +16 MB, little-endian.
 */
#include <exec/types.h>
#include <exec/libraries.h>
#include <utility/tagitem.h>
#include <libraries/configvars.h>
#include <proto/dos.h>
#include <proto/exec.h>
#include <inline/macros.h>
#include <stdio.h>
#include <string.h>
#include "boardops.h"
#include "div.h"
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
#define PCI_DEVICE_VIRGE   0x5631           /* ViRGE (86C325)                   */
#define PCI_DEVICE_VIRGEDX 0x8a01           /* ViRGE/DX, /GX (86C375, 86C385)   */
#define PCI_BAR0_HIGH      0x12             /* bits 31-16 of the first BAR      */
#define PCI_COMMAND        0x04
#define PCI_CMD_IO         0x0001
#define PCI_CMD_MEM        0x0002

/* CyberVision 64 (section 10) */
#define CV64_MFR       8512             /* autoconfig IDs                   */
#define CV64_PROD      34
#define CV64_CONTROL   0x0040001UL      /* board offsets: control register (write-only) */
#define CV64_VRAM      0x1400000UL      /* frame buffer                     */
#define CV64_IO        0x2000000UL      /* I/O ports                        */
#define CV64_RUN       0x04             /* control bits: 0 = reset the chip */
#define CV64_SWITCH    0x10             /* monitor switch: 1 = RTG, 0 = native */
#define CV64_MCLK_KHZ  50000            /* memory clock                     */

/* ---- VGA ports (offsets in the bridge's I/O space, §2) ---------------- */
#define SETUP_OPT  0x102            /* wake up a non-PCI Trio64           */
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
#define SETUP_VSE  0x46e8           /* wake up a non-PCI Trio64           */
#define ADVFUNC    0x4ae8           /* enhanced functions on/off (§3.6)   */

/* the drawing engine's ports (§8): 16-bit registers, accessed as such */
#define GE_CUR_Y   0x82e8
#define GE_CUR_X   0x86e8
#define GE_DEST_Y  0x8ae8
#define GE_DEST_X  0x8ee8
#define GE_AXSTP   0x8ae8           /* a line's axial step (= GE_DEST_Y)  */
#define GE_DIASTP  0x8ee8           /* and diagonal step (= GE_DEST_X)    */
#define GE_ERR     0x92e8           /* and error term                     */
#define GE_MAJ_CNT 0x96e8           /* width - 1, a line's length         */
#define GE_STAT    0x9ae8           /* read: GS_BUSY, FIFO status         */
#define GE_CMD     0x9ae8           /* write: starts the command          */
#define GS_BUSY    0x0200           /* the engine is drawing              */
#define GS_NOROOM  0x0080           /* FIFO status bit 1: no entry free   */
#define GE_BKGD    0xa2e8           /* background colour                  */
#define GE_FRGD    0xa6e8           /* foreground colour                  */
#define GE_WRTMASK 0xaae8
#define GE_BMIX    0xb6e8           /* background mix                     */
#define GE_FMIX    0xbae8           /* foreground mix                     */
#define GE_PIX     0xe2e8           /* pixel transfer: data from the CPU  */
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
#define MIX_SRC_VRAM 0x60           /* display memory, with a mix below   */
#define MIX_INVERT 0x20             /* the destination inverted           */
#define BMIX_COLOUR 0x07            /* the background colour, as it is    */
#define BMIX_KEEP  0x03             /* the destination left alone         */
#define PIX_MONO   0x0080           /* GM_PIXCNTL: CPU bits pick the mix  */
#define CMD_LINE   0x2011           /* Bresenham line, draw, write        */
#define CMD_FILL   0x4011           /* rectangle, draw, write             */
#define CMD_BLT    0xc011           /* BitBlt, draw, write                */
#define CMD_PLANE  0x0002           /* across the plane: one CPU bit per pixel */
#define CMD_XPOS   0x0020
#define CMD_YMAJOR 0x0040           /* a line's long axis is Y            */
#define CMD_YPOS   0x0080
#define CMD_CPU    0x0100           /* wait for data from the CPU, 8 bits
                                       at a time (bus size 0)             */
#define GE_MAX     4095             /* 12-bit coordinates                 */

/* the sprite (section 5.1) */
#define SPRITE_WORDS  (64 * 64 / 16)    /* size of each mask              */
#define SPRITE_BYTES  1024          /* size and alignment of an image     */
#define SPRITE_FG     0x4a          /* CRTC registers: the two colours    */
#define SPRITE_BG     0x4b

/* ---- ViRGE memory-mapped registers (§9): 32 bits, little-endian, at
 * BAR 0 + 16 MB ---------------------------------------------------------- */
#define V_MMIO_OFFSET  0x01000000UL
#define V_MMIO_END     0x01010000UL
#define VS_PRI_CTRL    0x8180       /* primary stream: pixel format        */
#define VS_CHROMA      0x8184
#define VS_SEC_CTRL    0x8190
#define VS_CHROMA_UP   0x8194
#define VS_SEC_STRETCH 0x8198
#define VS_BLEND       0x81a0
#define VS_PRI_FB0     0x81c0       /* primary stream: display start       */
#define VS_PRI_FB1     0x81c4
#define VS_PRI_STRIDE  0x81c8
#define VS_DBL_BUFFER  0x81cc
#define VS_SEC_FB0     0x81d0
#define VS_SEC_FB1     0x81d4
#define VS_SEC_STRIDE  0x81d8
#define VS_OPAQUE      0x81dc
#define VS_K1          0x81e0
#define VS_K2          0x81e4
#define VS_DDA_VERT    0x81e8
#define VS_PRI_START   0x81f0
#define VS_PRI_SIZE    0x81f4
#define VS_SEC_START   0x81f8
#define VS_SEC_SIZE    0x81fc
#define VM_FIFO        0x8200       /* memory port controls                */
#define VM_MIU         0x8204
#define VM_STREAMS_TO  0x8208
#define VM_MISC_TO     0x820c
#define V_SUBSYS_STAT  0x8504       /* bit 13: the engine is idle          */
#define VE_SRC_BASE    0xa4d4       /* the 2D engine                       */
#define VE_DEST_BASE   0xa4d8
#define VE_STRIDES     0xa4e4       /* destination << 16 | source          */
#define VE_MONO_PAT0   0xa4e8
#define VE_MONO_PAT1   0xa4ec
#define VE_PAT_FG      0xa4f4
#define VE_CMD         0xa500       /* starts the operation                */
#define VE_SIZE        0xa504       /* (width - 1) << 16 | height          */
#define VE_SRC_XY      0xa508       /* x << 16 | y                         */
#define VE_DEST_XY     0xa50c
#define VC_DRAW        0x00000020UL
#define VC_MONO_PAT    0x00000100UL
#define VC_ROP_SRC     (0xccUL << 17)
#define VC_ROP_PAT     (0xf0UL << 17)
#define VC_XPOS        0x02000000UL
#define VC_YPOS        0x04000000UL
#define VC_BITBLT      0x00000000UL
#define VC_RECT        0x10000000UL
#define VE_MAX_XY      2047          /* 11-bit coordinates                */
#define VE_MAX_STRIDE  0xff8
#define VE_MAX_BASE    0x3ffff8UL

#define XTAL_KHZ   14318
#define VCO_MIN    35000            /* PLL limits (§4)                    */
#define VCO_MAX    240000
#define PLL_HALVE  24500            /* below this the PLL runs at twice the
                                       clock and SR15 bit 4 halves it      */
#define V_VCO_MIN  135000           /* the ViRGE's PLL (§9.2)             */
#define V_VCO_MAX  270000

enum { CHIP_TRIO64, CHIP_VIRGE, CHIP_VIRGE_DX };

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
    UBYTE  format;            /* pixel format of the mode (PF_*)           */
    ULONG  sprite;            /* VRAM offset of the two sprite images      */
    UBYTE  spriteShown;       /* which one is visible (0 or 1)             */
    UBYTE  chip;              /* CHIP_*                                    */
    BOOL   streams;           /* ViRGE: the mode is shown by the streams
                                 processor (32-bit pixels)                 */
    volatile UBYTE *mmio;     /* ViRGE: the memory-mapped registers, or NULL
                                 when the bridge does not reach them       */
    volatile UBYTE *cv64;     /* CyberVision 64 control register, or NULL  */
    BOOL   swapIO;            /* 16-bit port values byte-swapped (PCI)     */
    UBYTE  geFree;            /* command FIFO entries known to be free     */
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

/* A ViRGE register: 32 bits, little-endian */
static inline void mm_w(struct S3Priv *p, UWORD reg, ULONG v)
{
    *(volatile ULONG *)(p->mmio + reg) = (v << 24) | ((v & 0xff00) << 8) | ((v >> 8) & 0xff00) | (v >> 24);
}

static inline ULONG mm_r(struct S3Priv *p, UWORD reg)
{
    ULONG v = *(volatile ULONG *)(p->mmio + reg);
    return (v << 24) | ((v & 0xff00) << 8) | ((v >> 8) & 0xff00) | (v >> 24);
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
 * openpci.library has set; it is not touched. On a CyberVision 64, it's
 * always at 4 MB. */
static void virge_wake(struct PrismBoard *b);
static void s3_clock(ULONG khz, ULONG vcoMin, ULONG vcoMax, UBYTE *lo, UBYTE *hi);

/* Set the CyberVision 64's memory clock, since there's no BIOS to do it
 * (section 10). Pulsing SR15 bit 0 loads the new clock. Bit 7 is only for
 * 55 MHz and up. */
static void cv64_mclk(struct PrismBoard *b)
{
    UBYTE sr10, sr11, sr15 = rseq(b, 0x15) & ~0x81;

    s3_clock(CV64_MCLK_KHZ, V_VCO_MIN, VCO_MAX, &sr10, &sr11);
    wseq(b, 0x10, sr10);
    wseq(b, 0x11, sr11);
    wseq(b, 0x15, sr15);
    wseq(b, 0x15, sr15 | 0x01);
    wseq(b, 0x15, sr15);
}

static void s3_wake(struct PrismBoard *b)
{
    struct S3Priv *p = b->priv;

    s3_unlock(b);
    if (p->awake)
        return;
    if (p->chip != CHIP_TRIO64) {
        virge_wake(b);
        p->awake = TRUE;
        return;
    }
    wseq(b, 0x01, 0x21);                /* screen off                       */
    mcrt(b, 0x11, 0x80, 0x00);          /* CR0-CR7 writable                 */
    wcrt(b, 0x31, 0x08);                /* enhanced memory mapping          */
    wcrt(b, 0x32, 0x00);
    wcrt(b, 0x35, 0x00);                /* bank 0                           */
    wcrt(b, 0x6a, 0x00);
    wcrt(b, 0x53, 0x00);                /* no memory-mapped I/O             */
    if (p->cv64) {
        cv64_mclk(b);
        wcrt(b, 0x59, 0x00);            /* frame buffer at 4 MB             */
        wcrt(b, 0x5a, 0x40);
    }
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

/* The ViRGE's one-time set-up (§9.1), after the X.org driver's. The
 * frame buffer window follows the PCI BAR by itself on most chips; some
 * ViRGE/DX do not copy it into CR59/CR5A, so it is written there. */
static void virge_wake(struct PrismBoard *b)
{
    struct S3Priv *p = b->priv;
    UWORD bar = pci_read_config_word(PCI_BAR0_HIGH, p->dev);

    wseq(b, 0x01, 0x21);                /* screen off                       */
    mcrt(b, 0x11, 0x80, 0x00);          /* CR0-CR7 writable                 */
    if (bar) {
        wcrt(b, 0x59, bar >> 8);
        wcrt(b, 0x5a, bar & 0xff);
    }
    wcrt(b, 0x31, 0x8c);                /* enhanced memory mapping, no 64 KB window */
    wcrt(b, 0x32, 0x00);
    wcrt(b, 0x35, 0x00);                /* bank 0                           */
    wcrt(b, 0x6a, 0x00);
    wcrt(b, 0x53, 0x08);                /* the memory-mapped registers at +16 MB */
    wcrt(b, 0x58, 0x13);                /* linear addressing, 4 MB window   */
    mcrt(b, 0x40, 0x01, 0x00);
    wcrt(b, 0x63, 0x00);
    wcrt(b, 0x66, 0x8b);                /* enhanced mode, with the engine in reset ... */
    wcrt(b, 0x66, 0x89);                /* ... and out of it                */
    wcrt(b, 0x67, 0x00);                /* streams off                      */
    wcrt(b, 0x45, 0x00);                /* sprite off                       */
    wcrt(b, 0x55, 0x00);
    wcrt(b, 0x56, 0x00);                /* syncs driven                     */
    wcrt(b, 0x54, 0x00);
    wcrt(b, 0x65, 0x00);
    wcrt(b, 0x43, 0x00);
    wseq(b, 0x0d, 0x00);                /* syncs normal, feature connector off */
    wseq(b, 0x18, 0x00);
    if (p->mmio) {
        mm_w(p, VM_FIFO, 0x00010400);
        mm_w(p, VM_MIU, 0);
        mm_w(p, VM_STREAMS_TO, 0x0808);
        mm_w(p, VM_MISC_TO, 0x08080810);
    }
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
    /* VESA CVT: the GTF one s3_gtf() makes needs 80.16 MHz, over the limit (#75) */
    { 1280, 768, 60, 79500, 1344, 1472, 1664,  771,  778,  798, 0, 1 },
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
static void s3_clock(ULONG khz, ULONG vcoMin, ULONG vcoMax, UBYTE *sr12, UBYTE *sr13)
{
    ULONG best = 0xffffffff;
    UWORD n, r;

    *sr12 = 0x65; *sr13 = 0x60;         /* 25.057 MHz fallback            */
    for (r = 0; r < 4; r++) {
        ULONG vco = khz << r;
        if (vco < vcoMin || vco > vcoMax)
            continue;
        for (n = 1; n <= 31; n++) {
            ULONG mm = udiv(vco * (n + 2) + XTAL_KHZ / 2, XTAL_KHZ);   /* M + 2 */
            ULONG f, err;
            if (mm < 3 || mm > 129)
                continue;
            f = (XTAL_KHZ * mm) / (n + 2);
            if (f < vcoMin || f > vcoMax)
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
    duty10 = 300 - udiv(3 * hperiod, 1000);                     /* blanking share, tenths of a percent */
    if (duty10 < 100)
        duty10 = 100;
    hblank = (w * duty10 / (1000 - duty10) + 8) / 16 * 16;
    htotal = w + hblank;
    hsync = (udiv(htotal * 8, 100) + 4) / 8 * 8;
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
    /* a ViRGE shows 4-byte pixels through its streams processor: 11-bit
     * sizes, a 12-bit row length */
    if (((struct S3Priv *)b->priv)->chip != CHIP_TRIO64 && bpp == 4 &&
        (t->w > 2047 || t->h > 2047 || pitch > 0xfff))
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
 * Horizontal values are in 8-pixel cells, times `hmul`; vertical in lines.
 *
 * The blank ends are the low 6 (horizontal, CR3 and CR5 bit 7) and 8
 * (vertical, CR16) bits of the count where blanking stops, and the chip
 * stops at the first count after the start that matches them. It never
 * matches on a line's or frame's last count (X.org's vgaHW.c calls such
 * cores "KGA"): an end there is missed and the blank runs on into the next
 * line or frame. A ViRGE/DX lost x < 288 and y < 12 of 640x480 like that.
 * So both blanks end one count before the total, and the horizontal one
 * at most 63 cells after its start, where the 6-bit match still finds it;
 * a wider blanking interval keeps its tail as border. CR5D bit 3, "End
 * Horizontal Blank bit 6" in the ViRGE data book (§18), is not that on a
 * ViRGE/DX: set, the blank ran on to the next match. */
static void write_crtc(struct PrismBoard *b, const struct S3Timing *t, UBYTE hmul, ULONG pitch8)
{
    UWORD ht, hd, hs, he, hbs, hbe, fifo, vt, vd, vs, ve, vbs, vbe;
    UBYTE x;

    ht  = t->ht / 8 * hmul - 5;       hd  = t->w / 8 * hmul - 1;
    hs  = t->hss / 8 * hmul;          he  = t->hse / 8 * hmul;
    hbs = hd + 1;                     hbe = t->ht / 8 * hmul - 2;
    fifo = (ht + hs + 1) / 2;         /* where the display FIFO starts fetching */
    if (fifo <= hs)
        fifo = hs + 1;
    vt  = t->vt - 2;                  vd  = (t->dbl ? t->h * 2 : t->h) - 1;
    vs  = t->vss;                     ve  = t->vse;
    vbs = vd + 1;                     vbe = t->vt - 2;
    if (hbe - hbs > 63)
        hbe = hbs + 63;
    if (vbe - vbs > 127)              /* in reach of a 7-bit CR16 too  */
        vbe = vbs + 127;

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
     * FIFO position. The sync end field is 5 bits: bit 5 lets the sync
     * run on to the second match, for a sync longer than 32 cells (32
     * itself is the first match, the start does not count). Bit 3 would
     * stretch the blank the same way: unused. */
    x = ((ht >> 8) & 0x01) | ((hd >> 7) & 0x02) | ((hbs >> 6) & 0x04) |
        ((hs >> 4) & 0x10) | ((fifo >> 2) & 0x40);
    if (he - hs > 32)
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
    struct S3Priv *p = b->priv;
    ULONG a = off >> 2;                  /* the CRTC counts in 4-byte units (§3.5) */

    if (p->streams) {                    /* the primary stream has its own (§9.3) */
        mm_w(p, VS_PRI_FB0, off);
        return;
    }
    wcrt(b, 0x69, (a >> 16) & 0x0f);
    wcrt(b, 0x0c, (a >> 8) & 0xff);
    wcrt(b, 0x0d, a & 0xff);
}

/* The graphics controller as every mode has it: CPU writes go to memory
 * as they are (no set/reset, rotate or logic op, write mode 0, every bit) */
static void s3_graphics(struct PrismBoard *b)
{
    wgrc(b, 0x00, 0x00);
    wgrc(b, 0x01, 0x00);
    wgrc(b, 0x02, 0x00);
    wgrc(b, 0x03, 0x00);
    wgrc(b, 0x04, 0x00);
    wgrc(b, 0x05, 0x40);                          /* 256-colour shift     */
    wgrc(b, 0x06, 0x01);                          /* graphics             */
    wgrc(b, 0x07, 0x0f);
    wgrc(b, 0x08, 0xff);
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
    p->format = m->format;

    s3_wake(b);
    /* no hardware sprite in the doubled modes: old Amiberry versions show it
     * in the wrong place, and it's untested on a real Trio64 */
    if (p->chip == CHIP_TRIO64) {
        if (t->dbl) {
            b->flags &= ~PBF_HW_CURSOR;
            wcrt(b, 0x45, 0x00);
        } else
            b->flags |= PBF_HW_CURSOR;
    }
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
    switch (m->format) {
    case PF_RGB555LE: cr67 = 0x30; break;
    case PF_RGB565LE: cr67 = 0x50; break;
    case PF_BGRA32:   cr67 = 0xd0; break;
    default:          cr67 = 0x00; break;
    }
    if (p->chip == CHIP_TRIO64) {
        sr15 = rseq(b, 0x15) & ~0x33;
        if (khz < PLL_HALVE) {
            khz *= 2;
            sr15 |= 0x10;
        }
        s3_clock(khz, VCO_MIN, VCO_MAX, &sr12, &sr13);
        wseq(b, 0x12, sr12);
        wseq(b, 0x13, sr13);
        wseq(b, 0x15, sr15);
        wseq(b, 0x15, sr15 | 0x02);
        wseq(b, 0x15, sr15 | 0x22);
        wseq(b, 0x15, sr15 | 0x02);
        mseq(b, 0x18, 0x80, 0x00);                /* one pixel a clock    */

        /* §3.4: 15- and 16-bit pixels take the horizontal counters at twice
         * the values */
        write_crtc(b, t, bpp == 2 ? 2 : 1, m->bytesPerRow >> 3);

        wcrt(b, 0x31, 0x08);                      /* enhanced mapping; old start bits 0 */
        wcrt(b, 0x33, bpp == 1 ? 0x22 : 0x02);    /* 8-bit: blank the whole border */
        wcrt(b, 0x34, 0x10);                      /* FIFO fetch position from CR3B */
        wcrt(b, 0x3a, 0x35);                      /* 256 colours and up, enhanced */
        /* pixel length (CR50 bits 5-4) and the colour mode (CR67 bits 7-4) */
        mcrt(b, 0x50, 0x30, (bpp - 1) << 4);
        wcrt(b, 0x67, cr67);
    } else {
        /* §9.2: the same PLL with a VCO of 135-270 MHz; SR15 bit 7 is the
         * two-cycle memory write, bits 1-0 stay set */
        ULONG dbytes8 = m->bytesPerRow >> 3;

        p->streams = FALSE;
        wcrt(b, 0x67, 0x00);                      /* streams off while the mode changes */
        sr15 = 0x83;
        if (khz < V_VCO_MIN / 8) {
            khz *= 2;
            sr15 |= 0x10;
        }
        s3_clock(khz, V_VCO_MIN, V_VCO_MAX, &sr12, &sr13);
        wseq(b, 0x12, sr12);
        wseq(b, 0x13, sr13);
        /* The load below takes the memory clock from SR10/SR11 too (ViRGE
         * data book §9.2). With no BIOS run they read 00/00, no PLL setting
         * (N and M start at 1, data book §9.1), and a ViRGE/DX then ran at
         * 14.3 MHz: too slow for the display at 1024x768x16. 45/56 is
         * 45.0 MHz, the chip's power-on clock (data book §17, SR10); 41/2E,
         * 57.3 MHz, also worked. */
        wseq(b, 0x10, 0x45);
        wseq(b, 0x11, 0x56);
        wseq(b, 0x18, 0x00);                      /* one pixel a clock    */
        i = rseq(b, 0x15) & ~0x21;
        wseq(b, 0x15, i | 0x03);
        wseq(b, 0x15, i | 0x23);
        wseq(b, 0x15, i | 0x03);
        wseq(b, 0x15, sr15);

        /* 15 and 16 bits without the streams processor: the horizontal
         * counters at twice the values, as on the Trio64 */
        write_crtc(b, t, bpp == 2 ? 2 : 1, dbytes8);

        wcrt(b, 0x31, 0x8c);
        wcrt(b, 0x33, 0x20);
        wcrt(b, 0x34, 0x10);                      /* FIFO fetch position from CR3B */
        wcrt(b, 0x3a, 0x95);                      /* 256 colours and up, enhanced, no PCI bursts */
        wcrt(b, 0x65, bpp == 1 ? 0x00 : bpp == 2 ? 0x10 : 0x20);    /* blank delay */
        if (p->chip == CHIP_VIRGE_DX) {
            wcrt(b, 0x86, 0x80);                  /* DAC power saving off (bright left edge) */
            wcrt(b, 0x91, dbytes8 & 0xff);        /* the row length again */
            wcrt(b, 0x90, 0x80 | ((dbytes8 >> 8) & 0x07));
        }
        if (bpp == 4) {
            /* §9.3: 4-byte pixels are the primary stream, X.8.8.8 */
            mm_w(p, VM_FIFO, 0x00010000);
            mm_w(p, VS_PRI_CTRL, 0x07000000);
            mm_w(p, VS_CHROMA, 0);
            mm_w(p, VS_SEC_CTRL, 0x03000000);
            mm_w(p, VS_CHROMA_UP, 0);
            mm_w(p, VS_SEC_STRETCH, 0);
            mm_w(p, VS_BLEND, 0x01000000);
            mm_w(p, VS_PRI_FB0, p->panOffset);
            mm_w(p, VS_PRI_FB1, 0);
            mm_w(p, VS_PRI_STRIDE, m->bytesPerRow);
            mm_w(p, VS_DBL_BUFFER, 0);
            mm_w(p, VS_SEC_FB0, 0);
            mm_w(p, VS_SEC_FB1, 0);
            mm_w(p, VS_SEC_STRIDE, 1);
            mm_w(p, VS_OPAQUE, 0x40000000);
            mm_w(p, VS_K1, 0);
            mm_w(p, VS_K2, 0);
            mm_w(p, VS_DDA_VERT, 0);
            mm_w(p, VS_PRI_START, 0x00010001);
            mm_w(p, VS_PRI_SIZE, ((ULONG)(t->w - 1) << 16) | (t->dbl ? t->h * 2 : t->h));
            mm_w(p, VS_SEC_START, 0x07ff07ff);
            mm_w(p, VS_SEC_SIZE, 0x00010001);
            wcrt(b, 0x67, cr67 | 0x0c);           /* streams on           */
            p->streams = TRUE;
        } else {
            if (p->mmio)
                mm_w(p, VM_FIFO, 0x00010400);
            wcrt(b, 0x67, cr67);
        }
    }

    s3_graphics(b);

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

/* The drawing engine (§8).
 *
 * An 8514-style engine: rectangles in x, y on a bitmap whose width is one
 * of a few fixed sizes (CR50), pixel size from CR50 too. A PrismSurface is
 * a VRAM offset and a pitch, so a surface is drawn into when its pitch is
 * one of those widths and its start falls on a pixel the 12-bit
 * coordinates reach; everything else is declined and drawn on the CPU.
 * Every operation returns with the engine idle.
 *
 * Its registers are 16-bit ports. A CyberVision 64 passes a 16-bit access
 * to the chip with its value as it is; a PCI bridge keeps each byte at its
 * address, so the value is byte-swapped (swapIO). */
static inline UWORD ge_stat(struct PrismBoard *b)
{
    UWORD v = *(volatile UWORD *)(b->regs + GE_STAT);
    return ((struct S3Priv *)b->priv)->swapIO ? __builtin_bswap16(v) : v;
}

/* The command FIFO entries the status shows free, up to 8: status bit n,
 * register bit 8 - n, is clear when at least n are (the Trio64's other
 * 5 entries show in bits 15-11). */
static UBYTE ge_free(UWORD stat)
{
    UBYTE n = 8;

    while (n && (stat & (0x100 >> n)))
        n--;
    return n;
}

/* Read the status until none of the bits in `mask` are set, and note the
 * free FIFO entries it shows. A full FIFO is waited out; only an engine
 * that never answers, for 2,000,000 reads (seconds), gives FALSE, and
 * PrismD then draws on the CPU from there on. */
static BOOL ge_wait(struct PrismBoard *b, UWORD mask)
{
    ULONG n;
    UWORD s;

    if (b->flags & PBF_ACCEL_BROKEN)
        return FALSE;
    for (n = 0; n < 2000000; n++)
        if (!((s = ge_stat(b)) & mask)) {
            ((struct S3Priv *)b->priv)->geFree = ge_free(s);
            return TRUE;
        }
    b->flags |= PBF_ACCEL_BROKEN;
    return FALSE;
}

static BOOL ge_idle(struct PrismBoard *b)
{
    return ge_wait(b, GS_BUSY);
}

/* An engine register. The original Trio64, as on the CV64, drops a write
 * that finds its FIFO full (the V+ and later hold the bus instead), so a
 * write with no entry known to be free waits for one. Out of line:
 * inlined at every write it made the driver 9 KB bigger. */
static __attribute__((noinline)) void ge_w(struct PrismBoard *b, UWORD port, UWORD v)
{
    struct S3Priv *p = b->priv;

    if (!p->geFree && !ge_wait(b, GS_NOROOM))
        return;
    p->geFree--;
    *(volatile UWORD *)(b->regs + port) = p->swapIO ? __builtin_bswap16(v) : v;
}

/* Start the command. FALSE: the engine was given up on before it was
 * written, so nothing was drawn. */
static BOOL ge_cmd(struct PrismBoard *b, UWORD cmd)
{
    ge_w(b, GE_CMD, cmd);
    return !(b->flags & PBF_ACCEL_BROKEN);
}

/* Not once the engine is given up on: on a bridge that does not pass its
 * ports on, the status reads busy for ever, and every call would sit out
 * the whole timeout. */
static void s3_WaitBlit(struct PrismBoard *b)
{
    if (((struct S3Priv *)b->priv)->bpp && !(b->flags & PBF_ACCEL_BROKEN))
        ge_idle(b);
}

/* A pixel as the 68k stores it, to a colour register: the byte at the
 * lowest address is the chip's low byte, so a 16-bit half is swapped. A
 * 4-byte pixel goes in as two halves, first bytes first (GM_MISC written
 * before resets which half is next). */
static void ge_colour(struct PrismBoard *b, UWORD port, UBYTE bpp, ULONG c)
{
    if (bpp == 4) {
        ge_w(b, port, __builtin_bswap16(c >> 16));
        ge_w(b, port, __builtin_bswap16(c));
    } else if (bpp == 2)
        ge_w(b, port, __builtin_bswap16(c));
    else
        ge_w(b, port, c);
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
    if (b->flags & PBF_ACCEL_BROKEN)
        return FALSE;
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
    if (!ge_cmd(b, CMD_FILL | CMD_XPOS | CMD_YPOS))
        return PR_DECLINED;
    /* an overwrite: PrismD can draw it again on the CPU */
    return ge_idle(b) ? PR_DONE : PR_FAILED;
}

static enum PrismResult s3_blt(struct PrismBoard *b, const struct PrismSurface *s,
                               const struct PrismSurface *d, UWORD sx, UWORD sy,
                               UWORD dx, UWORD dy, UWORD w, UWORD h, UBYTE mix)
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
    ge_mix(b, p, mix);
    ge_w(b, GE_CUR_X, sox);
    ge_w(b, GE_CUR_Y, soy);
    ge_w(b, GE_DEST_X, dox);
    ge_w(b, GE_DEST_Y, doy);
    ge_w(b, GE_MAJ_CNT, w - 1);
    ge_w(b, GE_MULTI, GM_MIN_CNT | (h - 1));
    if (!ge_cmd(b, cmd))
        return PR_DECLINED;
    return ge_idle(b) ? PR_DONE : PR_FAILED;
}

static enum PrismResult s3_copy(struct PrismBoard *b, const struct PrismSurface *s,
                                const struct PrismSurface *d, UWORD sx, UWORD sy,
                                UWORD dx, UWORD dy, UWORD w, UWORD h)
{
    return s3_blt(b, s, d, sx, sy, dx, dy, w, h, MIX_VRAM);
}

/* A minterm blit: the engine's mixes are all 16 operations on source and
 * destination, numbered its own way (§8). NOT destination reads no
 * source: a fill with that mix. */
static enum PrismResult s3_rop(struct PrismBoard *b, const struct PrismSurface *s,
                               const struct PrismSurface *d, UWORD sx, UWORD sy,
                               UWORD dx, UWORD dy, UWORD w, UWORD h, UBYTE mt)
{
    static const UBYTE mixes[16] = {     /* by minterm >> 4: 8 = S&D, 4 = S&~D, 2 = ~S&D, 1 = ~S&~D */
        0x1, 0xf, 0xe, 0x4,  0xd, 0x0, 0x5, 0x8,  0xc, 0x6, 0x3, 0x9,  0x7, 0xa, 0xb, 0x2
    };
    struct S3Priv *p = b->priv;
    ULONG ox, oy;

    mt >>= 4;
    if (mt != 5)
        return s3_blt(b, s, d, sx, sy, dx, dy, w, h, MIX_SRC_VRAM | mixes[mt]);
    if ((b->flags & PBF_ACCEL_BROKEN) || !ge_origin(d, dx, dy, w, h, &ox, &oy))
        return PR_DECLINED;
    if (!ge_idle(b))
        return PR_DECLINED;
    if (!ge_format(b, d->pitch, d->bpp))
        return PR_DECLINED;
    ge_mix(b, p, MIX_INVERT);
    ge_w(b, GE_CUR_X, ox);
    ge_w(b, GE_CUR_Y, oy);
    ge_w(b, GE_MAJ_CNT, w - 1);
    ge_w(b, GE_MULTI, GM_MIN_CNT | (h - 1));
    if (!ge_cmd(b, CMD_FILL | CMD_XPOS | CMD_YPOS))
        return PR_DECLINED;
    return ge_idle(b) ? PR_DONE : PR_FAILED;
}

/* Solid lines with the engine's Bresenham (§8.1). PrismD's rule
 * (line_solid in render.c): after i steps along the long axis the line
 * has moved round(i * S / L) along the short one, halves rounded up,
 * from the starting end. The engine draws a pixel, then steps the short
 * axis too when its error term is >= 0, adding the diagonal step, or
 * else adds the axial one: started at 2S - L that is exactly the rule. */
static enum PrismResult s3_line(struct PrismBoard *b, const struct PrismSurface *d,
                                WORD x, WORD y, WORD dx, WORD dy, ULONG c)
{
    struct S3Priv *p = b->priv;
    UWORD ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy, l, s;
    UWORD cmd = CMD_LINE;
    ULONG ox, oy;

    if ((b->flags & PBF_ACCEL_BROKEN) ||
        !ge_origin(d, dx < 0 ? x + dx : x, dy < 0 ? y + dy : y, ax + 1, ay + 1, &ox, &oy))
        return PR_DECLINED;
    /* the starting end, from the box's top left corner */
    if (dx < 0) ox += ax;
    if (dy < 0) oy += ay;
    if (ax >= ay) { l = ax; s = ay; }
    else          { l = ay; s = ax; cmd |= CMD_YMAJOR; }
    if (dx >= 0) cmd |= CMD_XPOS;
    if (dy >= 0) cmd |= CMD_YPOS;
    if (!ge_idle(b))
        return PR_DECLINED;
    if (!ge_format(b, d->pitch, d->bpp))
        return PR_DECLINED;
    ge_mix(b, p, MIX_COLOUR);
    if (d->bpp == 4)
        ge_w(b, GE_MULTI, GM_MISC);
    ge_colour(b, GE_FRGD, d->bpp, c);
    ge_w(b, GE_CUR_X, ox);
    ge_w(b, GE_CUR_Y, oy);
    /* 14-bit two's complement; l is at most 4095, so 2S - 2L fits */
    ge_w(b, GE_AXSTP, 2 * s);
    ge_w(b, GE_DIASTP, (UWORD)(2 * s - 2 * l) & 0x3fff);
    ge_w(b, GE_ERR, (UWORD)(2 * s - l) & 0x3fff);
    ge_w(b, GE_MAJ_CNT, l);              /* l + 1 pixels, both ends */
    if (!ge_cmd(b, cmd))
        return PR_DECLINED;
    /* an overwrite: PrismD can draw it again on the CPU */
    return ge_idle(b) ? PR_DONE : PR_FAILED;
}

/* Text and templates (§8.2): a rectangle fill whose pixels take the
 * foreground mix where the CPU's bit is 1 and the background mix where
 * it is 0. The bits go in a byte at a time through the pixel transfer
 * port, the leftmost pixel in bit 7 as in an Amiga template; every row
 * starts with a new byte, its unused bits are dropped. */
static enum PrismResult s3_expand(struct PrismBoard *b, const struct PrismSurface *d,
                                  UWORD x, UWORD y, UWORD w, UWORD h, const UBYTE *src,
                                  ULONG mod, ULONG fg, ULONG bg, BOOL transparent)
{
    struct S3Priv *p = b->priv;
    ULONG ox, oy, rb = ((ULONG)w + 7) >> 3, k;
    UWORD r;

    if ((b->flags & PBF_ACCEL_BROKEN) || !ge_origin(d, x, y, w, h, &ox, &oy))
        return PR_DECLINED;
    if (!ge_idle(b))
        return PR_DECLINED;
    if (!ge_format(b, d->pitch, d->bpp))
        return PR_DECLINED;
    ge_mix(b, p, MIX_COLOUR);
    ge_w(b, GE_BMIX, transparent ? BMIX_KEEP : BMIX_COLOUR);
    if (d->bpp == 4)
        ge_w(b, GE_MULTI, GM_MISC);
    ge_colour(b, GE_FRGD, d->bpp, fg);
    if (!transparent) {
        if (d->bpp == 4)
            ge_w(b, GE_MULTI, GM_MISC);
        ge_colour(b, GE_BKGD, d->bpp, bg);
    }
    ge_w(b, GE_MULTI, GM_PIXCNTL | PIX_MONO);
    ge_w(b, GE_CUR_X, ox);
    ge_w(b, GE_CUR_Y, oy);
    ge_w(b, GE_MAJ_CNT, w - 1);
    ge_w(b, GE_MULTI, GM_MIN_CNT | (h - 1));
    if (!ge_cmd(b, CMD_FILL | CMD_XPOS | CMD_YPOS | CMD_CPU | CMD_PLANE))
        return PR_DECLINED;
    /* the data goes through the command FIFO too, a byte per entry, as
     * the data book has it for 8-bit transfers */
    for (r = 0; r < h; r++, src += mod)
        for (k = 0; k < rb; k++) {
            if (!p->geFree && !ge_wait(b, GS_NOROOM))
                return PR_FAILED;
            p->geFree--;
            outb(b, GE_PIX, src[k]);
        }
    if (!ge_idle(b))
        return PR_FAILED;
    ge_w(b, GE_MULTI, GM_PIXCNTL);       /* fills, copies, lines: foreground mix */
    /* JAM2 an overwrite, JAM1 writes only the foreground: PrismD can
     * draw either again on the CPU */
    return PR_DONE;
}

static const struct PrismOps s3_ops = {
    .fill = s3_fill, .copy = s3_copy, .expand = s3_expand, .line = s3_line,
    .rop = s3_rop
};

/* ---- the ViRGE's drawing engine (§9.4) ------------------------------------
 *
 * Rectangles on a bitmap given by a base address and a row length, both
 * multiples of 8 bytes, with 11-bit coordinates; 1- and 2-byte pixels
 * (3 too, not 4: 32-bit screens are drawn on the CPU). The base is put
 * at the rectangle's own first row, so only the width is limited.
 */
static BOOL ve_idle(struct PrismBoard *b)
{
    struct S3Priv *p = b->priv;
    ULONG n;
    for (n = 0; n < 1000000; n++)
        if (mm_r(p, V_SUBSYS_STAT) & 0x2000)
            return TRUE;
    b->flags |= PBF_ACCEL_BROKEN;
    return FALSE;
}

static void virge_WaitBlit(struct PrismBoard *b)
{
    struct S3Priv *p = b->priv;
    if (p->bpp && p->mmio && !(b->flags & PBF_ACCEL_BROKEN))
        ve_idle(b);
}

/* Where a rectangle of a surface is for the engine: the base (a multiple
 * of 8) and the x of its left edge from there. FALSE: not one it can
 * address. */
static BOOL ve_origin(const struct PrismSurface *d, UWORD x, UWORD y, UWORD w, UWORD h,
                      ULONG *base, ULONG *ox)
{
    ULONG a;

    if (!(d->flags & PSF_VRAM) || !w || !h || (d->bpp != 1 && d->bpp != 2) ||
        !d->pitch || (d->pitch & 7) || d->pitch > VE_MAX_STRIDE)
        return FALSE;
    a = d->offset + (ULONG)y * d->pitch + (ULONG)x * d->bpp;
    if ((a & 7) % d->bpp)
        return FALSE;
    *base = a & ~7UL;
    *ox = (a & 7) / d->bpp;
    return *base <= VE_MAX_BASE && *ox + w <= VE_MAX_XY + 1 && h <= VE_MAX_XY;
}

static enum PrismResult virge_fill(struct PrismBoard *b, const struct PrismSurface *d,
                                   UWORD x, UWORD y, UWORD w, UWORD h, ULONG colour)
{
    struct S3Priv *p = b->priv;
    ULONG base, ox;

    if ((b->flags & PBF_ACCEL_BROKEN) || !p->mmio || !ve_origin(d, x, y, w, h, &base, &ox))
        return PR_DECLINED;
    if (!ve_idle(b))
        return PR_DECLINED;              /* nothing written */
    /* a pixel as the 68k stores it: the byte at the lowest address is the
     * chip's low byte */
    if (d->bpp == 2)
        colour = ((colour >> 8) & 0xff) | ((colour & 0xff) << 8);
    else
        colour &= 0xff;
    mm_w(p, VE_DEST_BASE, base);
    mm_w(p, VE_STRIDES, (d->pitch << 16) | d->pitch);
    mm_w(p, VE_MONO_PAT0, 0xffffffff);
    mm_w(p, VE_MONO_PAT1, 0xffffffff);
    mm_w(p, VE_PAT_FG, colour);
    mm_w(p, VE_SIZE, ((ULONG)(w - 1) << 16) | h);
    mm_w(p, VE_DEST_XY, ox << 16);
    mm_w(p, VE_CMD, VC_RECT | VC_DRAW | VC_MONO_PAT | VC_ROP_PAT | VC_XPOS | VC_YPOS |
                    ((ULONG)(d->bpp - 1) << 2));
    /* an overwrite: PrismD can draw it again on the CPU */
    return ve_idle(b) ? PR_DONE : PR_FAILED;
}

static enum PrismResult virge_copy(struct PrismBoard *b, const struct PrismSurface *s,
                                   const struct PrismSurface *d, UWORD sx, UWORD sy,
                                   UWORD dx, UWORD dy, UWORD w, UWORD h)
{
    struct S3Priv *p = b->priv;
    ULONG sbase, sox, dbase, dox;
    ULONG cmd = VC_BITBLT | VC_DRAW | VC_ROP_SRC | ((ULONG)(d->bpp - 1) << 2);
    ULONG y = 0;

    if ((b->flags & PBF_ACCEL_BROKEN) || !p->mmio || s->pitch != d->pitch || s->bpp != d->bpp ||
        !ve_origin(s, sx, sy, w, h, &sbase, &sox) || !ve_origin(d, dx, dy, w, h, &dbase, &dox))
        return PR_DECLINED;
    if (!ve_idle(b))
        return PR_DECLINED;
    /* the same row length on both sides, so memory order is drawing
     * order: when the destination comes later, copy from the far end */
    if (dbase + dox * d->bpp > sbase + sox * s->bpp) {
        sox += w - 1;  dox += w - 1;
        y = h - 1;
    } else
        cmd |= VC_XPOS | VC_YPOS;
    mm_w(p, VE_SRC_BASE, sbase);
    mm_w(p, VE_DEST_BASE, dbase);
    mm_w(p, VE_STRIDES, (d->pitch << 16) | s->pitch);
    mm_w(p, VE_SIZE, ((ULONG)(w - 1) << 16) | h);
    mm_w(p, VE_SRC_XY, (sox << 16) | y);
    mm_w(p, VE_DEST_XY, (dox << 16) | y);
    mm_w(p, VE_CMD, cmd);
    return ve_idle(b) ? PR_DONE : PR_FAILED;
}

static const struct PrismOps virge_ops = { .fill = virge_fill, .copy = virge_copy };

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

/* Set one of the Trio64 sprite's two colours to pointer colour 1-3. The register
 * takes a pixel in the screen's format: at 8 bits, pen 17-19. */
static void sprite_colour(struct PrismBoard *b, UBYTE reg, UBYTE pen, const UBYTE *rgb)
{
    struct S3Priv *p = b->priv;
    const UBYTE *c = rgb + (pen - 1) * 3;
    ULONG v;

    switch (p->format) {
    case PF_RGB555LE: v = ((c[0] >> 3) << 10) | ((c[1] >> 3) << 5) | (c[2] >> 3); break;
    case PF_RGB565LE: v = ((c[0] >> 3) << 11) | ((c[1] >> 2) << 5) | (c[2] >> 3); break;
    case PF_BGRA32:   v = ((ULONG)c[0] << 16) | (c[1] << 8) | c[2]; break;
    default:          v = (16 + pen) * 0x010101UL; break;
    }
    (void)rcrt(b, 0x45);                 /* start with the low byte */
    wcrt(b, reg, v & 0xff);
    wcrt(b, reg, (v >> 8) & 0xff);
    wcrt(b, reg, v >> 16);
}

static ULONG colour_distance(const UBYTE *rgb, UBYTE pen1, UBYTE pen2)
{
    const UBYTE *c1 = rgb + (pen1 - 1) * 3, *c2 = rgb + (pen2 - 1) * 3;
    LONG dr = c1[0] - c2[0], dg = c1[1] - c2[1], db = c1[2] - c2[2];

    return dr * dr + dg * dg + db * db;
}

/* The hardware sprite has only two colours, but Amiga pointers have three:
 * merge the two that look most alike. (The sprite can also invert the
 * background, but that makes it invisible on grey.)
 *
 * Writing to a visible sprite image can crash a Trio64, so keep two images:
 * update the hidden one, then swap them. */
static void s3_CursorImage(struct PrismBoard *b, const UBYTE *img, const UBYTE *rgb)
{
    static UWORD plane0[SPRITE_WORDS], plane1[SPRITE_WORDS];
    struct S3Priv *p = b->priv;
    UBYTE shown = p->spriteShown ^ 1;
    ULONG offset = p->sprite + shown * SPRITE_BYTES;
    volatile UWORD *d = (volatile UWORD *)(b->vram + offset);
    UWORD only1 = 0, only2 = 0, both = 0;    /* nonzero if colour 1, 2, 3 is used */
    UBYTE bg = 1, fg = 2;                    /* the two colours to show      */
    BOOL fg2 = TRUE, fg3 = TRUE;             /* show colour 2, 3 as fg or bg */
    UWORD i, k;

    for (i = 0; i < SPRITE_WORDS; i++) {
        UWORD w0 = 0, w1 = 0;
        for (k = 0; k < 16; k++) {
            UBYTE pen = *img++;
            w0 = (w0 << 1) | (pen & 1);
            w1 = (w1 << 1) | ((pen >> 1) & 1);
        }
        plane0[i] = w0;
        plane1[i] = w1;
        only1 |= w0 & ~w1;
        only2 |= w1 & ~w0;
        both  |= w0 & w1;
    }

    if (!only1) {                            /* colours 2 and 3 only */
        bg = 2;
        fg = 3;
        fg2 = FALSE;
    } else if (!only2) {                     /* 1 and 3 only */
        fg = 3;
    } else if (both) {
        ULONG d12 = colour_distance(rgb, 1, 2);
        ULONG d13 = colour_distance(rgb, 1, 3);
        ULONG d23 = colour_distance(rgb, 2, 3);

        if (d12 <= d13 && d12 <= d23) {      /* 2 looks like 1 */
            fg = 3;
            fg2 = FALSE;
        } else if (d13 <= d23)               /* 3 looks like 1 */
            fg3 = FALSE;
    }

    for (i = 0; i < SPRITE_WORDS; i++) {
        UWORD w0 = plane0[i], w1 = plane1[i];

        *d++ = ~(w0 | w1);                   /* AND mask: 1 = transparent    */
        *d++ = (fg2 ? w1 & ~w0 : 0) |        /* XOR mask: 1 = fg, 0 = bg     */
               (fg3 ? w1 & w0 : 0);
    }
    sprite_colour(b, SPRITE_BG, bg, rgb);
    sprite_colour(b, SPRITE_FG, fg, rgb);
    wcrt(b, 0x4c, (offset >> 18) & 0x0f);
    wcrt(b, 0x4d, (offset >> 10) & 0xff);
    p->spriteShown = shown;
}

static void s3_CursorShow(struct PrismBoard *b, BOOL on)
{
    mcrt(b, 0x45, 0x01, on ? 0x01 : 0x00);
}

/* Writing CR48 makes the new position take effect, so do it last. */
static void s3_CursorMove(struct PrismBoard *b, WORD x, WORD y)
{
    wcrt(b, 0x46, (x >> 8) & 0x07);
    wcrt(b, 0x47, x & 0xff);
    wcrt(b, 0x49, y & 0xff);
    wcrt(b, 0x4e, 0x00);                 /* no offset into the image */
    wcrt(b, 0x4f, 0x00);
    wcrt(b, 0x48, (y >> 8) & 0x07);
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

/* Switch the monitor to RTG or native video. Old Amiberry versions ignore the
 * switch bit and check if the chip's display is on (SR1 bit 5), so change both. */
static void cv64_SetSwitch(struct PrismBoard *b, BOOL rtg)
{
    struct S3Priv *p = b->priv;

    *p->cv64 = rtg ? CV64_RUN | CV64_SWITCH : CV64_RUN;
    if (p->bpp)
        mseq(b, 0x01, 0x20, rtg ? 0x00 : 0x20);
}

/* PrismD is quitting: picture off. */
static void s3_Shutdown(struct PrismBoard *b)
{
    struct S3Priv *p = b->priv;

    if (p->bpp) {
        wseq(b, 0x08, 0x06);
        mseq(b, 0x01, 0x20, 0x20);
        if (b->flags & PBF_HW_CURSOR)
            s3_CursorShow(b, FALSE);
        if (p->streams) {
            wcrt(b, 0x67, 0x00);
            p->streams = FALSE;
        }
        p->bpp = 0;
    }
}

/* The card goes back to whoever wants it next when the driver ends
 * (driver_retain), shut down or not: PrismTest ends without a shutdown. */
static void s3_Release(void)
{
    struct S3Priv *p = &s3priv;

    if (p->cv64) {
        *p->cv64 = CV64_RUN;             /* back to native video */
        p->cv64 = NULL;
    }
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

/* A ViRGE's memory size (CR36 bits 7-5: 000 4 MB, 100 2 MB) comes from
 * straps, and 4 MB need pin 50 as RAS1 for the second bank (SRA bit 6,
 * power-on 0; ViRGE data book §7, §17 SRA, §18 CR36). With no BIOS run a
 * 4 MB ViRGE/DX came up with CR36 FE and SRA 00, and only its first 2 MB
 * answered. So: 4 MB with RAS1, else 2 MB with pin 50 as it was, else the
 * straps as they came; the memory test says which holds. The /DX then
 * gets its one DRAM mode, 1-cycle EDO (CR36 bits 3-2 = 00; 10 and 11 are
 * reserved there, DX data book §4). */
static ULONG virge_MemSize(struct PrismBoard *b, ULONG limit)
{
    struct S3Priv *p = b->priv;
    UBYTE cr36 = rcrt(b, 0x36), sra = rseq(b, 0x0a);
    ULONG size;

    wcrt(b, 0x36, cr36 & 0x1f);
    wseq(b, 0x0a, sra | 0x40);
    if ((size = s3_MemSize(b, limit)) < 0x400000) {
        wseq(b, 0x0a, sra & ~0x40);
        wcrt(b, 0x36, (cr36 & 0x1f) | 0x80);
        if ((size = s3_MemSize(b, limit)) < 0x200000) {
            wseq(b, 0x0a, sra);
            wcrt(b, 0x36, cr36);
            size = s3_MemSize(b, limit);
        }
    }
    if (p->chip == CHIP_VIRGE_DX)
        mcrt(b, 0x36, 0x0c, 0x00);
    return size;
}

/* Supported chips, by PCI device ID (which is also in CR2D and CR2E) */
static const struct S3Chip { UWORD device; UBYTE chip; const char *name; } chips[] = {
    { PCI_DEVICE_TRIO64,  CHIP_TRIO64,   "Trio64"   },
    { PCI_DEVICE_VIRGE,   CHIP_VIRGE,    "ViRGE"    },
    { PCI_DEVICE_VIRGEDX, CHIP_VIRGE_DX, "ViRGE/DX" },
};

/* Initialize the chip and fill in the PrismBoard. The caller has already set
 * b->regs, b->vram and p->name. Returns FALSE if the chip doesn't respond. */
static BOOL s3_init(struct PrismBoard *b, const struct S3Chip *chip, ULONG memSize)
{
    struct S3Priv *p = &s3priv;

    b->priv      = p;
    p->awake     = FALSE;
    p->bpp       = 0;
    p->panOffset = 0;
    p->gePitch   = 0;
    p->chip      = chip->chip;
    p->streams   = FALSE;
    p->swapIO    = p->cv64 == NULL;
    p->geFree    = 0;
    /* a ViRGE's registers are 16 MB into its BAR: only when the bridge
     * maps that much of it */
    p->mmio      = p->chip != CHIP_TRIO64 && memSize >= V_MMIO_END ? b->vram + V_MMIO_OFFSET : NULL;

    /* is the chip there behind the ports? (§2.1, §9) On some WinUAE
     * versions, a CyberVision 64's CR2E reads 0, so check CR30 instead. */
    s3_unlock(b);
    if (rcrt(b, 0x2d) != chip->device >> 8 ||
        (rcrt(b, 0x2e) != (chip->device & 0xff) && !(p->cv64 && rcrt(b, 0x30) == 0xe1))) {
        printf("PrismD: %s: the chip does not answer at its VGA ports ($%08lx)\n",
               p->name, (unsigned long)b->regs);
        return FALSE;
    }
    s3_wake(b);
    /* CPU writes as a mode set leaves them: all four planes, chain-4, and
     * the graphics controller out of the way. Without a BIOS these are
     * what the chip came up with (a ViRGE/DX: map mask 0, write mode 3),
     * the size test's writes did not land, and 2 MB were found as 1 MB. */
    wseq(b, 0x02, 0x0f);
    wseq(b, 0x04, 0x0e);
    s3_graphics(b);
    if (p->chip == CHIP_TRIO64)
        b->vramSize = s3_MemSize(b, memSize < 0x400000 ? memSize : 0x400000);
    else
        b->vramSize = virge_MemSize(b, memSize < 0x400000 ? memSize : 0x400000);

    /* pixels in PC byte order (§3.4) */
    b->formats   = PF_BIT(PF_CLUT8) | PF_BIT(PF_RGB565LE) | PF_BIT(PF_RGB555LE) | PF_BIT(PF_BGRA32);
    if (p->chip == CHIP_TRIO64) {
        /* the engine sees all of VRAM as one bitmap: a rectangle that runs
         * over the end of its rows is not one for it (ge_origin) */
        b->flags    = PBF_BLIT_32 | PBF_ROW_ALIGN;
        b->ops      = &s3_ops;
        b->waitBlit = s3_WaitBlit;
    } else {
        b->flags    = 0;
        if (p->mmio) {
            b->ops      = &virge_ops;
            b->waitBlit = virge_WaitBlit;
        } else {
            /* no registers: no engine, and no streams processor for
             * 4-byte pixels */
            b->formats &= ~PF_BIT(PF_BGRA32);
            b->flags   |= PBF_ACCEL_BROKEN;
            printf("PrismD: %s: the bridge maps %lu MB of the card, the registers at 16 MB are "
                   "out of reach - no blitter, no 32-bit\n", p->name, (unsigned long)(memSize >> 20));
        }
    }
    b->name      = p->name;
    b->maxWidth  = 1280;
    b->maxHeight = 1024;

    if (p->chip == CHIP_TRIO64) {
        /* reserve the end of VRAM for the sprite images */
        b->vramSize   -= 2 * SPRITE_BYTES;
        p->sprite      = b->vramSize;
        b->flags      |= PBF_HW_CURSOR;
        b->cursorImage = s3_CursorImage;
        b->cursorShow  = s3_CursorShow;
        b->cursorMove  = s3_CursorMove;
    }
    b->setMode         = s3_SetMode;
    b->checkMode       = s3_CheckMode;
    b->setDisplayStart = s3_SetDisplayStart;
    b->setPalette      = s3_SetPalette;
    b->waitVBlank      = s3_WaitVBlank;
    b->setPower        = s3_SetPower;
    b->shutdown        = s3_Shutdown;
    return TRUE;
}

/* Find a CyberVision 64 (section 10) */
static BOOL cv64_probe(struct PrismBoard *b)
{
    struct S3Priv *p = &s3priv;
    struct ConfigDev *cd = driver_find(NULL, CV64_MFR, CV64_PROD);
    UBYTE *base;

    if (!cd)
        return FALSE;
    base = cd->cd_BoardAddr;
    b->configDev = cd;
    b->regs      = base + CV64_IO;
    b->vram      = base + CV64_VRAM;
    p->cv64      = base + CV64_CONTROL;
    strcpy(p->name, "CyberVision 64");

    *p->cv64 = 0;                        /* reset; also byte swap off, native video */
    Delay(1);
    *p->cv64 = CV64_RUN;
    Delay(1);
    outb(b, SETUP_VSE, 0x10);            /* enter setup mode */
    outb(b, SETUP_OPT, 0x01);            /* wake up the chip */
    outb(b, SETUP_VSE, 0x08);            /* leave setup mode */

    if (!s3_init(b, &chips[0], 0x400000)) {
        s3_Release();
        return FALSE;
    }
    b->setSwitch = cv64_SetSwitch;
    return TRUE;
}

/* Find a PCI card, using openpci.library */
static BOOL pci_probe(struct PrismBoard *b)
{
    struct S3Priv *p = &s3priv;
    struct TagItem find[] = {
        { PRM_Vendor, PCI_VENDOR_S3 }, { PRM_Device, PCI_DEVICE_TRIO64 }, { TAG_DONE, 0 } };
    ULONG revision = 0, mem = 0, memSize = 0, io = 0, owner = 0;
    UWORD c;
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
    /* the first card of a kind this drives that nobody has taken
     * (Picasso96's own driver, say) */
    for (c = 0; c < sizeof(chips) / sizeof(chips[0]); c++) {
        find[1].ti_Data = chips[c].device;
        for (dev = NULL; (dev = FindBoardA(dev, find)); ) {
            owner = 0; mem = 0; io = 0; memSize = 0;
            GetBoardAttrsA(dev, attrs);
            if (!owner && mem && io && memSize >= 0x100000)
                break;
        }
        if (dev)
            break;
    }
    if (!dev)
        goto fail;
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
    sprintf(p->name, "S3 %s%s PCI", chips[c].name,
            chips[c].chip == CHIP_TRIO64 && (revision & 0x40) ? "V+" : "");
    if (s3_init(b, &chips[c], memSize))
        return TRUE;

fail:
    s3_Release();
    return FALSE;
}

static BOOL s3_probe(struct PrismBoard *b)
{
    return cv64_probe(b) || pci_probe(b);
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
