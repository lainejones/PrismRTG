/* SPDX-License-Identifier: GPL-3.0-only */
/* The Warp driver against a register array: what it writes for each mode,
 * both clock methods, the display start, the way back to the Amiga's
 * picture, the blitter commands and the sprite. The 16-bit values are the
 * constants of the NetBSD driver (warpgfxreg.h), the rest what csgfx.card
 * was seen to write (docs/warp-hw.md). No card is involved. */
#include <assert.h>
#include <stdio.h>
#define WARP_FAKE
#include "../src/drv_warp.c"
struct ExpansionBase *ExpansionBase = NULL; /* not common: keeps libnix from auto-opening it */

#define REG(off) (fakeRegs[(off) / 4])

static struct PrismBoard board;

static void fresh(BOOL pll)
{
    memset(fakeRegs, 0, sizeof(fakeRegs));
    REG(R_CLK_STATUS) = CLK_READY | (pll ? CLK_DRP_PRESENT : 0);
    REG(R_FIRMWARE) = pll ? 0x0123456aUL : 0x01234560UL;
    memset(&board, 0, sizeof(board));
    assert(warp_probe(&board));
    assert(priv.drp == (pll ? 1 : 0));
}

static BOOL set(UWORD w, UWORD h, UBYTE f)
{
    struct PrismMode m = { w, h, f, 0, 0, 0 };
    return board.setMode(&board, &m);
}

static void timing_is(ULONG a, ULONG b, ULONG c, ULONG d, ULONG e, ULONG f, ULONG g)
{
    assert(REG(0x100) == a && REG(0x104) == b && REG(0x108) == c && REG(0x10c) == d &&
           REG(0x110) == e && REG(0x114) == f && REG(0x118) == g);
}

int main(void)
{
    struct PrismMode m;
    struct PrismSurface s, d;
    static UBYTE img[CURSOR_SIZE * CURSOR_SIZE];
    static const UBYTE rgb[9] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99 };
    UWORD i;

    /* ---- fixed clock slots (firmware before 3076) ---- */
    fresh(FALSE);
    assert(board.formats == (PF_BIT(PF_CLUT8) | PF_BIT(PF_RGB565BE) | PF_BIT(PF_BGRA32)));

    /* the six 16-bit modes of the NetBSD header: FORMAT_PITCH, timing, clock slot, commit */
    assert(set(640, 480, PF_RGB565BE));
    /* the clock is on slot 0 already, and ready: it is left alone */
    assert(REG(R_FORMAT) == 0x14078050UL && REG(R_CLK_CTRL) == 0 && REG(R_MODE) == (0x80 | 0x08 | 3));
    timing_is(0x280, 0x00280320, 0x002902f0, 0x1e0, 0x001e020d, 0x001ea1ec, 0x0020d320);
    assert(REG(R_INT_CTRL) == 2 && REG(R_AUX) == 0 && !(REG(R_SCALE) & 0x3c));
    assert(set(800, 600, PF_RGB565BE));
    assert(REG(R_FORMAT) == 0x19096064UL && REG(R_CLK_CTRL) == 0x11 && REG(R_MODE) == (0x80 | 0x08));
    timing_is(0x320, 0x00320420, 0x003483c8, 0x258, 0x00258274, 0x0025925d, 0x00274420);
    assert(set(1280, 720, PF_RGB565BE));
    assert(REG(R_FORMAT) == 0x280b40a0UL && REG(R_CLK_CTRL) == 0x13 && REG(R_MODE) == (0x80 | 0x08));
    timing_is(0x500, 0x00500672, 0x0056e596, 0x2d0, 0x002d02ee, 0x002d52da, 0x002ee672);
    assert(set(1024, 768, PF_RGB565BE));
    assert(REG(R_FORMAT) == 0x200c0080UL && REG(R_CLK_CTRL) == 0x12 && REG(R_MODE) == (0x80 | 0x08 | 3));
    assert(set(1280, 1024, PF_RGB565BE));
    assert(REG(R_FORMAT) == 0x281000a0UL && REG(R_CLK_CTRL) == 0x14 && REG(R_MODE) == (0x80 | 0x08));
    assert(set(1920, 1080, PF_RGB565BE));
    assert(REG(R_FORMAT) == 0x3c10e0f0UL && REG(R_CLK_CTRL) == 0x15 && REG(R_MODE) == (0x80 | 0x08));
    timing_is(0x780, 0x00780898, 0x007d8804, 0x438, 0x00438465, 0x0043c441, 0x00465898);

    /* 8-bit and 32-bit: the row length in 16 bytes, and the format bits */
    assert(set(640, 480, PF_CLUT8));
    assert(REG(R_FORMAT) == ((40UL << 22) | (240UL << 11) | 40) && REG(R_MODE) == (0x80 | 3));
    assert(set(640, 480, PF_BGRA32));
    assert(REG(R_FORMAT) == ((160UL << 22) | (240UL << 11) | 160) && REG(R_MODE) == (0x80 | 0x10 | 3));
    assert(set(1920, 1080, PF_BGRA32) == FALSE);    /* 8.3 MB: more than the fake's 4 MB */
    assert(REG(R_MODE) == (0x80 | 0x10 | 3));       /* a refused mode writes nothing */

    /* 640x400: only the horizontal sync negative, 70 Hz */
    assert(set(640, 400, PF_CLUT8));
    assert(REG(R_MODE) == (0x80 | 2) && REG(R_CLK_CTRL) == 0x10);
    timing_is(0x280, 0x00280320, 0x002902f0, 0x190, 0x001901c1, 0x0019c19e, 0x001c1320);
    m = (struct PrismMode){ 640, 400, PF_CLUT8, 70, 0, 0 };
    assert(board.checkMode(&board, &m) && m.bytesPerRow == 640);
    m.refresh = 60;
    assert(!board.checkMode(&board, &m));

    /* a doubled mode: 320x240 in the 640x480 timing */
    assert(set(320, 240, PF_RGB565BE));
    assert(REG(R_FORMAT) == ((40UL << 22) | (120UL << 11) | 40));
    assert((REG(R_SCALE) & 0x3c) == 0x14 && REG(R_AUX) == 0x2000 && REG(R_MODE) == (0x80 | 0x40 | 0x08 | 3));
    timing_is(0x280, 0x00280320, 0x002902f0, 0x1e0, 0x001e020d, 0x001ea1ec, 0x0020d320);
    board.cursorMove(&board, 10, 20);
    assert(REG(R_SPRITE_X) == 20 && REG(R_SPRITE_Y) == 40);
    assert(set(640, 480, PF_RGB565BE));
    assert(!(REG(R_SCALE) & 0x3c) && REG(R_AUX) == 0);
    board.cursorMove(&board, 10, 20);
    assert(REG(R_SPRITE_X) == 10 && REG(R_SPRITE_Y) == 20);

    /* modes that need the PLL, sizes the board has no timing for, formats it has not */
    assert(!set(1680, 1050, PF_RGB565BE) && !set(1360, 768, PF_RGB565BE) && !set(960, 540, PF_CLUT8));
    assert(!set(1440, 900, PF_CLUT8) && !set(1000, 700, PF_CLUT8));
    assert(!set(800, 600, PF_RGB24) && !set(800, 600, PF_RGB565LE) && !set(800, 600, PF_ARGB32));
    /* an oversized (autoscroll) pitch is refused */
    m = (struct PrismMode){ 800, 600, PF_RGB565BE, 0, 0, 1024 };
    assert(!board.checkMode(&board, &m));
    m.pitchPixels = 800;
    assert(board.checkMode(&board, &m) && m.bytesPerRow == 1600);
    /* rows are whole 16 bytes */
    assert(warp_bpr(&board, 100, 1, 1) == 112 && warp_bpr(&board, 100, 1, 2) == 208 &&
           warp_bpr(&board, 100, 1, 4) == 400 && warp_bpr(&board, 800, 1, 1) == 800);

    /* the display start counts in 16 bytes */
    board.setDisplayStart(&board, 0x123400);
    assert(REG(R_START) == 0x12340);

    /* the palette */
    board.setPalette(&board, 5, 3, rgb);
    assert(REG(R_PALETTE + 20) == 0x112233 && REG(R_PALETTE + 24) == 0x445566 && REG(R_PALETTE + 28) == 0x778899);

    /* to the Amiga's picture and back: 1280x1024 at 108 MHz, 32-bit layout, frame buffer bit clear */
    board.setSwitch(&board, FALSE);
    assert(REG(R_MODE) == 0x10 && REG(R_CLK_CTRL) == 0x14);
    assert(REG(R_FORMAT) == ((320UL << 22) | (512UL << 11) | 320));
    timing_is(0x500, 0x00500698, 0x005305a0, 0x400, 0x0040042a, 0x00401404, 0x0042a698);
    board.setDisplayStart(&board, 0x2000);          /* remembered, not written */
    assert(REG(R_START) == 0x12340);
    board.setSwitch(&board, TRUE);
    assert(REG(R_MODE) == (0x80 | 0x08 | 3) && REG(R_CLK_CTRL) == 0x10 && REG(R_FORMAT) == 0x14078050UL);
    assert(REG(R_START) == 0x200);

    /* ---- the blitter ---- */
    memset(&d, 0, sizeof(d));
    d.offset = 0x10000; d.allocation = 1600UL * 600; d.pitch = 1600; d.width = 800; d.height = 600;
    d.format = PF_RGB565BE; d.bpp = 2; d.flags = PSF_VRAM;
    assert(warp_fill(&board, &d, 10, 20, 30, 40, 0xf81f) == PR_DONE);
    assert(REG(R_BLT_CMD) == 6 && REG(R_BLT_DSTPITCH) == 1600 && REG(R_BLT_COLOUR) == 0xf81f);
    assert(REG(R_BLT_DST) == (ULONG)board.vram + 0x10000 + 20 * 1600 + 10 * 2);
    assert(REG(R_BLT_SIZE) == ((40UL << 16) | 30) && REG(R_BLT_DSTXY) == ((20UL << 16) | 10));
    assert(warp_copy(&board, &d, &d, 1, 2, 3, 4, 50, 60) == PR_DONE);
    assert(REG(R_BLT_CMD) == 5 && REG(R_BLT_SRCPITCH) == 1600 && REG(R_BLT_DSTPITCH) == 1600);
    assert(REG(R_BLT_SRC) == (ULONG)board.vram + 0x10000 + 2 * 1600 + 1 * 2);
    assert(REG(R_BLT_DST) == (ULONG)board.vram + 0x10000 + 4 * 1600 + 3 * 2);
    assert(REG(R_BLT_SRCXY) == ((2UL << 16) | 1) && REG(R_BLT_DSTXY) == ((4UL << 16) | 3));
    assert(warp_copy(&board, &d, &d, 0, 0, 5, 5, 1, 60) == PR_DECLINED);   /* one pixel wide */
    assert(warp_copy(&board, &d, &d, 0, 0, 5, 5, 60, 1) == PR_DECLINED);
    s = d; s.offset = 0x200000; s.pitch = 800; s.format = PF_CLUT8; s.bpp = 1; s.allocation = 800UL * 600;
    assert(warp_copy(&board, &s, &d, 0, 0, 0, 0, 8, 8) == PR_DECLINED);    /* two formats */
    assert(warp_fill(&board, &s, 3, 4, 5, 6, 0x42) == PR_DONE && REG(R_BLT_CMD) == 2);
    assert(REG(R_BLT_DST) == (ULONG)board.vram + 0x200000 + 4 * 800 + 3);
    assert(warp_copy(&board, &s, &s, 0, 0, 9, 9, 8, 8) == PR_DONE && REG(R_BLT_CMD) == 1);
    s.format = PF_BGRA32; s.bpp = 4; s.pitch = 3200;
    assert(warp_fill(&board, &s, 3, 4, 5, 6, 0x11223344) == PR_DONE && REG(R_BLT_CMD) == 10);
    assert(REG(R_BLT_DST) == (ULONG)board.vram + 0x200000 + 4 * 3200 + 3 * 4);
    assert(warp_copy(&board, &s, &s, 0, 0, 9, 9, 8, 8) == PR_DONE && REG(R_BLT_CMD) == 9);
    s.flags = 0;                                    /* not in VRAM: the CPU's */
    assert(warp_fill(&board, &s, 0, 0, 8, 8, 0) == PR_DECLINED);
    s.flags = PSF_VRAM; s.format = PF_RGB555BE;
    assert(warp_fill(&board, &s, 0, 0, 8, 8, 0) == PR_DECLINED);
    /* two bitmaps sharing memory are left to the CPU */
    s = d; s.offset = d.offset + 1600; s.pitch = 3200;
    assert(warp_copy(&board, &s, &d, 0, 0, 0, 0, 8, 8) == PR_DECLINED);
    /* a blitter that stays busy: the engine is reported wedged */
    REG(R_BLT_STATUS) = 0x01;
    assert(warp_fill(&board, &d, 0, 0, 8, 8, 0) == PR_FAILED);
    REG(R_BLT_STATUS) = 0;

    /* ---- the sprite: the last row written is row 47, pens 1 2 3 0 from the left ---- */
    img[47 * CURSOR_SIZE + 0] = 1; img[47 * CURSOR_SIZE + 1] = 2; img[47 * CURSOR_SIZE + 2] = 3;
    img[47 * CURSOR_SIZE + 15] = 3; img[47 * CURSOR_SIZE + 16] = 3;    /* column 16 is outside the sprite */
    REG(R_SCALE) |= 0x02;
    board.cursorImage(&board, img, rgb);
    assert(REG(R_SPRITE_DATA) == (1UL | (2UL << 2) | (3UL << 4) | (3UL << 30)));
    assert(!(REG(R_SCALE) & 0x02));
    assert(REG(R_SPRITE_RGB) == 0x112233 && REG(R_SPRITE_RGB + 4) == 0x445566 && REG(R_SPRITE_RGB + 8) == 0x778899);
    board.cursorShow(&board, TRUE);
    assert(REG(R_SCALE) & 0x01);
    board.cursorShow(&board, FALSE);
    assert(!(REG(R_SCALE) & 0x01));
    assert(board.cursorW == 16 && board.cursorH == 48);

    /* shutdown: sprite off, the Amiga's picture */
    board.cursorShow(&board, TRUE);
    board.shutdown(&board);
    assert(!(REG(R_SCALE) & 0x01) && REG(R_MODE) == 0x10);

    /* ---- the PLL (firmware 3076) ---- */
    fresh(TRUE);
    assert(set(1280, 720, PF_RGB565BE));
    assert(REG(R_FORMAT) == 0x280b40a0UL && REG(R_MODE) == (0x80 | 0x08));
    /* the last of the 23 records of 74.25 MHz went out, and the PLL is out of reset */
    assert(REG(R_DRP_ADDR) == 0x4f && (REG(R_DRP_DATA) & ~0x666fUL) == 0x1000);
    assert(!(REG(R_CLK_CTRL) & CLK_PLL_RESET));
    /* the modes that need it */
    assert(set(1680, 1050, PF_RGB565BE));
    assert(REG(R_FORMAT) == 0x349068d2UL && REG(R_MODE) == (0x80 | 0x08 | 1));
    timing_is(0x690, 0x00690730, 0x006c06e0, 0x41a, 0x0041a438, 0x0041d423, 0x00438730);
    assert(set(1360, 768, PF_RGB565BE));
    assert(REG(R_FORMAT) == 0x2a8c00aaUL && REG(R_MODE) == (0x80 | 0x08));
    timing_is(0x550, 0x00550700, 0x00590600, 0x300, 0x0030031b, 0x00303309, 0x0031b700);
    assert(set(960, 540, PF_CLUT8));
    assert((REG(R_SCALE) & 0x3c) == 0x14 && REG(R_MODE) == (0x80 | 0x40));
    /* a PLL access that times out: the mode is refused, the one before stays */
    REG(R_CLK_STATUS) |= CLK_DRP_ERROR;
    assert(!set(800, 600, PF_CLUT8));
    assert(priv.mode && priv.mode->w == 960);
    REG(R_CLK_STATUS) &= ~CLK_DRP_ERROR;
    /* the Amiga's picture in a 1920x1080 frame when the firmware says so */
    REG(R_PASSTHROUGH) = 0x01000001UL;
    board.setSwitch(&board, FALSE);
    assert(REG(R_MODE) == 0x10 && REG(R_FORMAT) == ((480UL << 22) | (540UL << 11) | 480));
    board.setSwitch(&board, TRUE);
    REG(R_PASSTHROUGH) = 0;
    board.setSwitch(&board, FALSE);
    assert(REG(R_FORMAT) == ((320UL << 22) | (512UL << 11) | 320));

    /* every mode of the table is a mode at all three depths when it fits */
    for (i = 0; i < NMODES; i++) {
        m = (struct PrismMode){ modes[i].w, modes[i].h, PF_CLUT8, 0, 0, 0 };
        assert(board.checkMode(&board, &m));
        assert(m.bytesPerRow == modes[i].w && !(m.bytesPerRow & 15));
    }
    puts("Warp modes passed");
    return 0;
}
