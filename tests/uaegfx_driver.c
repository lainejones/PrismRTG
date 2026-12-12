/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Stefan Reinauer
 * Copyright (C) 2026 Laine Jones */
/* Host unit test for drv_uaegfx.c under vamos: exercises the real 68k register
 * ABI against a WinUAE-compatible mock BoardInfo (15/16/24/32-bit formats,
 * BlitRectNoMaskCompleteDefault, 15-bit ROP guard, pitchPixels autoscroll,
 * hardware SetSplitPosition + cursor-Y compensation, and YUV SFT_MEMORYWINDOW
 * overlay via AllocBitMap/FreeBitMap). */
#include <assert.h>
#include <string.h>
#include "../src/drv_uaegfx.c"

struct Library *UtilityBase;
struct GfxBase *GfxBase = NULL;

static struct UAEPriv priv;
static struct PrismBoard board;
static UBYTE vram[65536];

static struct {
    int gcCalls, dacCalls, panCalls, dispCalls, swCalls;
    int splitCalls, spritePosCalls, createCalls, setAttrCalls, delCalls;
    int ropCalls;
    UWORD modeW, modeH;
    UBYTE modeDepth;
    RGBFTYPE dacFmt, panFmt;
    UBYTE *panAddr;
    UWORD panW, panH, bmeW, bmeH;
    WORD  lastSplitPos;
    int   splitYPos;       /* WinUAE vidinfo->splitypos (-1 = off, pos - 1) */
    WORD  winCursorX, winCursorY;
    /* overlay mock state mirroring WinUAE CreateFeature/SetFeatureAttrs/DeleteFeature */
    APTR  ovCookie;
    struct BitMap *ovBm;
    UBYTE *ovVram;
    UWORD ovPitch, ovRows;
    ULONG ovFmt, ovSrcW, ovSrcH, ovColor, ovOccl, ovActive;
    LONG  ovX, ovY, ovW, ovH;
} mock;

static void mock_wait(struct BoardInfo *bi __asm("a0"))
{
    assert(bi == &priv.bi);
}

static UWORD mock_calc_bpr(struct BoardInfo *bi __asm("a0"), UWORD w __asm("d0"),
                           UWORD h __asm("d1"), struct ModeInfo *mi __asm("a1"),
                           RGBFTYPE f __asm("d7"))
{
    (void)bi; (void)h; (void)mi;
    return (UWORD)(w * wirebytes(f));
}

static void mock_gc(struct BoardInfo *bi __asm("a0"), struct ModeInfo *mi __asm("a1"),
                    BOOL border __asm("d0"))
{
    assert(bi == &priv.bi && border);
    mock.gcCalls++;
    mock.modeW = mi->Width;
    mock.modeH = mi->Height;
    mock.modeDepth = mi->Depth;
}

static void mock_dac(struct BoardInfo *bi __asm("a0"), UWORD region __asm("d0"),
                     RGBFTYPE f __asm("d7"))
{
    assert(bi == &priv.bi && region == 0);
    mock.dacCalls++;
    mock.dacFmt = f;
}

static BOOL mock_display(struct BoardInfo *bi __asm("a0"), BOOL on __asm("d0"))
{
    assert(bi == &priv.bi);
    mock.dispCalls++;
    return !on;
}

static BOOL mock_switch(struct BoardInfo *bi __asm("a0"), BOOL on __asm("d0"))
{
    assert(bi == &priv.bi);
    mock.swCalls++;
    return !on;
}

static void mock_pan(struct BoardInfo *bi __asm("a0"), UBYTE *mem __asm("a1"),
                     UWORD w __asm("d0"), UWORD h __asm("d3"), WORD x __asm("d1"),
                     WORD y __asm("d2"), RGBFTYPE f __asm("d7"))
{
    assert(bi == &priv.bi && bi->BitMapExtra != NULL);
    assert(x == 0 && y == 0);
    mock.panCalls++;
    mock.panAddr = mem;
    mock.panW = w;
    mock.panH = h;
    mock.bmeW = bi->BitMapExtra->Width;
    mock.bmeH = bi->BitMapExtra->Height;
    mock.panFmt = f;
}

static void mock_palette(struct BoardInfo *bi __asm("a0"), UWORD start __asm("d0"),
                         UWORD count __asm("d1"))
{
    (void)bi; (void)start; (void)count;
}

static BOOL mock_sprite(struct BoardInfo *bi __asm("a0"), BOOL on __asm("d0"),
                        RGBFTYPE f __asm("d7"))
{
    (void)bi; (void)on; (void)f;
    return TRUE;
}

static void mock_sprite_img(struct BoardInfo *bi __asm("a0"), RGBFTYPE f __asm("d7"))
{
    (void)bi; (void)f;
}

static void mock_sprite_col(struct BoardInfo *bi __asm("a0"), UBYTE idx __asm("d0"),
                            UBYTE r __asm("d1"), UBYTE g __asm("d2"), UBYTE b __asm("d3"),
                            RGBFTYPE f __asm("d7"))
{
    (void)bi; (void)idx; (void)r; (void)g; (void)b; (void)f;
}

/* Mirrors WinUAE picasso_SetSpritePosition / unix_picasso_update_sprite_position */
static void mock_sprite_pos(struct BoardInfo *bi __asm("a0"), WORD x __asm("d0"),
                            WORD y __asm("d1"), RGBFTYPE f __asm("d7"))
{
    int my = bi->MouseY - bi->YOffset;
    (void)x; (void)y; (void)f;
    assert(bi == &priv.bi);
    if (mock.splitYPos >= 0)
        my += mock.splitYPos;
    mock.winCursorX = bi->MouseX - bi->XOffset;
    mock.winCursorY = (WORD)my;
    mock.spritePosCalls++;
}

/* Mirrors WinUAE picasso_SetSplitPosition / unix_picasso_set_split_position */
static void mock_set_split(struct BoardInfo *bi __asm("a0"), WORD pos __asm("d0"))
{
    assert(bi == &priv.bi);
    bi->YSplit = pos;
    mock.lastSplitPos = pos;
    mock.splitYPos = (int)pos - 1;
    mock.splitCalls++;
}

static void mock_fill(struct BoardInfo *bi __asm("a0"), struct RenderInfo *ri __asm("a1"),
                      WORD x __asm("d0"), WORD y __asm("d1"), WORD w __asm("d2"),
                      WORD h __asm("d3"), ULONG pen __asm("d4"), UBYTE mask __asm("d5"),
                      RGBFTYPE f __asm("d7"))
{
    fill_default(bi, ri, x, y, w, h, pen, mask, f);
}

static void mock_blit(struct BoardInfo *bi __asm("a0"), struct RenderInfo *ri __asm("a1"),
                      WORD sx __asm("d0"), WORD sy __asm("d1"), WORD dx __asm("d2"),
                      WORD dy __asm("d3"), WORD w __asm("d4"), WORD h __asm("d5"),
                      UBYTE mask __asm("d6"), RGBFTYPE f __asm("d7"))
{
    copy_default(bi, ri, sx, sy, dx, dy, w, h, mask, f);
}

static void mock_blit_nomask(struct BoardInfo *bi __asm("a0"), struct RenderInfo *s __asm("a1"),
                             struct RenderInfo *d __asm("a2"), WORD sx __asm("d0"), WORD sy __asm("d1"),
                             WORD dx __asm("d2"), WORD dy __asm("d3"), WORD w __asm("d4"), WORD h __asm("d5"),
                             UBYTE op __asm("d6"), RGBFTYPE f __asm("d7"))
{
    mock.ropCalls++;
    rtg_blit_nomask_default(bi, s, d, sx, sy, dx, dy, w, h, op, f);
}

static void parse_ov_tags(struct TagItem *ti)
{
    for (; ti && ti->ti_Tag != TAG_DONE; ti++) {
        switch (ti->ti_Tag) {
        case FA_SourceWidth:  mock.ovSrcW   = ti->ti_Data; break;
        case FA_SourceHeight: mock.ovSrcH   = ti->ti_Data; break;
        case FA_Format:       mock.ovFmt    = ti->ti_Data; break;
        case FA_Left:         mock.ovX      = (LONG)ti->ti_Data; break;
        case FA_Top:          mock.ovY      = (LONG)ti->ti_Data; break;
        case FA_Width:        mock.ovW      = (LONG)ti->ti_Data; break;
        case FA_Height:       mock.ovH      = (LONG)ti->ti_Data; break;
        case FA_Occlusion:    mock.ovOccl   = ti->ti_Data; break;
        case FA_Color:        mock.ovColor  = ti->ti_Data; break;
        case FA_Active:       mock.ovActive = ti->ti_Data; break;
        }
    }
}

/* Mirrors WinUAE picasso_CreateFeature / unix_picasso_create_feature */
static APTR mock_create_feature(struct BoardInfo *bi __asm("a0"), ULONG type __asm("d0"),
                                struct TagItem *tags __asm("a1"))
{
    struct BitMap *bm;
    assert(bi == &priv.bi && type == SFT_MEMORYWINDOW && !mock.ovCookie);
    assert(bi->AllocBitMap != NULL && bi->FreeBitMap != NULL);
    parse_ov_tags(tags);
    bm = (bi->AllocBitMap)(bi, mock.ovSrcW, mock.ovSrcH, NULL);
    if (!bm) return NULL;
    mock.ovBm = bm;
    mock.ovPitch = bm->BytesPerRow;
    mock.ovRows = bm->Rows;
    mock.ovVram = (UBYTE *)bm->Planes[0];
    assert(mock.ovVram >= vram && mock.ovVram < vram + sizeof(vram));
    mock.ovCookie = (APTR)0x12345678UL;
    mock.createCalls++;
    return mock.ovCookie;
}

static ULONG mock_set_feature_attrs(struct BoardInfo *bi __asm("a0"), APTR data __asm("a1"),
                                    ULONG type __asm("d0"), struct TagItem *tags __asm("a2"))
{
    assert(bi == &priv.bi && data == mock.ovCookie && type == SFT_MEMORYWINDOW);
    parse_ov_tags(tags);
    mock.setAttrCalls++;
    return 0;
}

static BOOL mock_delete_feature(struct BoardInfo *bi __asm("a0"), APTR data __asm("a1"),
                                ULONG type __asm("d0"))
{
    assert(bi == &priv.bi && data == mock.ovCookie && type == SFT_MEMORYWINDOW);
    (bi->FreeBitMap)(bi, mock.ovBm, NULL);
    mock.ovCookie = NULL;
    mock.ovBm = NULL;
    mock.delCalls++;
    return TRUE;
}

static void setup_mock(UWORD rgbFormats, ULONG biFlags)
{
    memset(&priv, 0, sizeof(priv));
    memset(&board, 0, sizeof(board));
    memset(&mock, 0, sizeof(mock));
    mock.splitYPos = -1;
    uae_init_boardinfo(&priv, NULL);
    priv.initialized = TRUE;
    priv.bi.MemoryBase = vram;
    priv.bi.MemorySize = sizeof(vram);
    priv.bi.RGBFormats = rgbFormats;
    priv.bi.Flags = biFlags;
    priv.bi.MaxHorResolution[CHUNKY] = 1920;   priv.bi.MaxVerResolution[CHUNKY] = 1080;
    priv.bi.MaxHorResolution[HICOLOR] = 1920;  priv.bi.MaxVerResolution[HICOLOR] = 1080;
    priv.bi.MaxHorResolution[TRUECOLOR] = 1920; priv.bi.MaxVerResolution[TRUECOLOR] = 1080;
    priv.bi.MaxHorResolution[TRUEALPHA] = 1920; priv.bi.MaxVerResolution[TRUEALPHA] = 1080;
    priv.bi.WaitBlitter = mock_wait;
    priv.bi.CalculateBytesPerRow = mock_calc_bpr;
    priv.bi.SetGC = mock_gc;
    priv.bi.SetDAC = mock_dac;
    priv.bi.SetDisplay = mock_display;
    priv.bi.SetSwitch = mock_switch;
    priv.bi.SetPanning = mock_pan;
    priv.bi.SetColorArray = mock_palette;
    priv.bi.FillRect = mock_fill;
    priv.bi.BlitRect = mock_blit;
    priv.bi.BlitRectNoMaskComplete = mock_blit_nomask;
    priv.bi.BlitTemplate = rtg_template_default;
    priv.bi.BlitPlanar2Chunky = rtg_planar_chunky;
    priv.bi.BlitPlanar2Direct = rtg_planar_direct;
    if (biFlags & BIF_HARDWARESPRITE) {
        priv.bi.SetSprite = mock_sprite;
        priv.bi.SetSpriteImage = mock_sprite_img;
        priv.bi.SetSpriteColor = mock_sprite_col;
        priv.bi.SetSpritePosition = mock_sprite_pos;
    }
    if (biFlags & BIF_VGASCREENSPLIT)
        priv.bi.SetSplitPosition = mock_set_split;
    if (biFlags & BIF_VIDEOWINDOW) {
        priv.bi.CreateFeature = mock_create_feature;
        priv.bi.SetFeatureAttrs = mock_set_feature_attrs;
        priv.bi.DeleteFeature = mock_delete_feature;
    }
    assert(uae_attach(&priv, &board));
    board_defaults(&board);
}

static void test_formats_and_flags(void)
{
    struct PrismMode m;
    /* All five depth slots enabled simultaneously (8, 15, 16, 24, 32) */
    setup_mock(RGBFF_CLUT | RGBFF_R5G5B5PC | RGBFF_R5G6B5PC | RGBFF_B8G8R8 | RGBFF_B8G8R8A8,
               BIF_BLITTER | BIF_HARDWARESPRITE | BIF_VGASCREENSPLIT | BIF_VIDEOWINDOW);
    assert(board.formats == (PF_BIT(PF_CLUT8) | PF_BIT(PF_RGB555LE) |
                             PF_BIT(PF_RGB565LE) | PF_BIT(PF_BGR24) | PF_BIT(PF_BGRA32)));
    assert((board.flags & (PBF_BLIT_24 | PBF_BLIT_32 | PBF_HW_CURSOR)) ==
           (PBF_BLIT_24 | PBF_BLIT_32 | PBF_HW_CURSOR));
    assert(board.blitMaxBytes == 32767 && board.blitMaxRows == 32767 && board.blitMaxPitch == 32767);
    assert(priv.bi.BlitRectNoMaskCompleteDefault == rtg_blit_nomask_default);
    assert(board.setSplit == uae_set_split);
    assert(board.overlaySet == uae_overlay_set && board.overlayOff == uae_overlay_off);

    /* 15-bit mode selects Depth = 15 and RGBFB_R5G5B5PC */
    memset(&m, 0, sizeof(m));
    m.width = 128; m.height = 64; m.format = PF_RGB555LE;
    assert(board.setMode(&board, &m));
    assert(mock.modeW == 128 && mock.modeH == 64 && mock.modeDepth == 15);
    assert(mock.dacFmt == RGBFB_R5G5B5PC && mock.panFmt == RGBFB_R5G5B5PC);
    assert(m.bytesPerRow == 256);

    /* 15-bit-only configuration (no 16-bit enabled in WinUAE) still works */
    setup_mock(RGBFF_CLUT | RGBFF_R5G5B5, BIF_BLITTER);
    assert(board.formats == (PF_BIT(PF_CLUT8) | PF_BIT(PF_RGB555BE)));
    assert(priv.pf[2] == PF_RGB555BE && priv.pf15 == PF_RGB555BE);
    memset(&m, 0, sizeof(m));
    m.width = 64; m.height = 64; m.format = PF_RGB555BE;
    assert(board.setMode(&board, &m));
    assert(mock.modeDepth == 15 && mock.dacFmt == RGBFB_R5G5B5);
    assert(board.setSplit == NULL && board.overlaySet == NULL);
}

static UBYTE expected_rop_byte(UBYTE s, UBYTE d, UBYTE op)
{
    switch (op & 0x0f) {
    case 0:  return 0x00;
    case 1:  return (UBYTE)(~(s | d));
    case 2:  return (UBYTE)((~s) & d);
    case 3:  return (UBYTE)(~s);
    case 4:  return (UBYTE)(s & (~d));
    case 5:  return (UBYTE)(~d);
    case 6:  return (UBYTE)(s ^ d);
    case 7:  return (UBYTE)(~(s & d));
    case 8:  return (UBYTE)(s & d);
    case 9:  return (UBYTE)(~(s ^ d));
    case 10: return d;
    case 11: return (UBYTE)((~s) | d);
    case 12: return s;
    case 13: return (UBYTE)(s | (~d));
    case 14: return (UBYTE)(s | d);
    default: return 0xff;
    }
}

static void test_nomask_default_and_15bit_rop(void)
{
    struct RenderInfo s, d;
    struct PrismSurface ss, ds;
    UBYTE buf[64], ref[64];
    ULONG i;
    UBYTE op;

    setup_mock(RGBFF_CLUT | RGBFF_R5G5B5PC | RGBFF_R5G6B5PC | RGBFF_B8G8R8A8, BIF_BLITTER);

    /* Overlapping upward and downward copy through BlitRectNoMaskCompleteDefault */
    for (i = 0; i < sizeof(buf); i++) buf[i] = ref[i] = (UBYTE)(i * 7 + 3);
    s.Memory = d.Memory = buf; s.BytesPerRow = d.BytesPerRow = 16; s.pad = d.pad = 0;
    s.RGBFormat = d.RGBFormat = RGBFB_CLUT;
    rtg_blit_nomask_default(&priv.bi, &s, &d, 2, 0, 4, 1, 8, 2, 12, RGBFB_CLUT);
    memmove(ref + 2 * 16 + 4, ref + 1 * 16 + 2, 8);
    memmove(ref + 1 * 16 + 4, ref + 0 * 16 + 2, 8);
    assert(!memcmp(buf, ref, sizeof(buf)));

    /* All 16 bitwise ROP opcodes on a single byte */
    for (op = 0; op < 16; op++) {
        UBYTE sb = 0x5a, db = 0x3c, exp;
        s.Memory = &sb; d.Memory = &db; s.BytesPerRow = d.BytesPerRow = 1;
        rtg_blit_nomask_default(&priv.bi, &s, &d, 0, 0, 0, 0, 1, 1, op, RGBFB_CLUT);
        exp = expected_rop_byte(0x5a, 0x3c, op);
        assert(db == exp);
    }

    /* 15-bit rtg_rop declines opcodes 4, 5, 13 (WinUAE masks bit 15) and runs XOR (6) */
    memset(&ss, 0, sizeof(ss)); memset(&ds, 0, sizeof(ds));
    ss.memory = vram; ss.offset = 0;    ss.allocation = 1024; ss.pitch = 32; ss.width = 16; ss.height = 16; ss.format = PF_RGB555LE; ss.bpp = 2; ss.flags = PSF_VRAM;
    ds.memory = vram; ds.offset = 1024; ds.allocation = 1024; ds.pitch = 32; ds.width = 16; ds.height = 16; ds.format = PF_RGB555LE; ds.bpp = 2; ds.flags = PSF_VRAM;
    mock.ropCalls = 0;
    assert(board_rop(&board, &ss, &ds, 0, 0, 0, 0, 8, 8, 0x40) == PR_DECLINED && !mock.ropCalls);
    assert(board_rop(&board, &ss, &ds, 0, 0, 0, 0, 8, 8, 0x50) == PR_DECLINED && !mock.ropCalls);
    assert(board_rop(&board, &ss, &ds, 0, 0, 0, 0, 8, 8, 0xd0) == PR_DECLINED && !mock.ropCalls);
    assert(board_rop(&board, &ss, &ds, 0, 0, 0, 0, 8, 8, 0x6a) == PR_DONE && mock.ropCalls == 1);
}

static void test_pitch_pixels(void)
{
    struct PrismMode m;
    setup_mock(RGBFF_CLUT | RGBFF_R5G6B5PC, BIF_BLITTER);

    /* pitchPixels < width rejected */
    memset(&m, 0, sizeof(m));
    m.width = 160; m.height = 100; m.format = PF_RGB565LE; m.pitchPixels = 128;
    assert(!board.checkMode(&board, &m));

    /* Oversized autoscroll screen: 160x100 viewport on a 256-pixel-wide bitmap */
    memset(&m, 0, sizeof(m));
    m.width = 160; m.height = 100; m.format = PF_RGB565LE; m.pitchPixels = 256;
    assert(board.checkMode(&board, &m));
    assert(m.bytesPerRow == 512);
    assert(board.setMode(&board, &m));
    assert(mock.modeW == 160 && mock.modeH == 100);
    assert(mock.bmeW == 256 && mock.bmeH == 100 && mock.panW == 256 && mock.panH == 100);

    /* Scroll to (32, 10): offset = 10*512 + 32*2 = 5184 */
    board.setDisplayStart(&board, 5184);
    assert(mock.panAddr == vram + 5184 && mock.bmeW == 256 && mock.bmeH == 100);
}

static void test_split_and_cursor(void)
{
    struct PrismMode m;
    setup_mock(RGBFF_R5G6B5PC, BIF_BLITTER | BIF_HARDWARESPRITE | BIF_VGASCREENSPLIT);
    memset(&m, 0, sizeof(m));
    m.width = 160; m.height = 100; m.format = PF_RGB565LE;
    assert(board.setMode(&board, &m));

    /* Non-zero bottom or out-of-range split rejected */
    assert(!board.setSplit(&board, 32000, 1024, 40));
    assert(!board.setSplit(&board, 32000, 0, 100));
    assert(mock.splitCalls == 0);

    /* Move cursor to display (50, 25), then enable split at line 40 */
    board.cursorMove(&board, 50, 25);
    assert(mock.winCursorX == 50 && mock.winCursorY == 25);

    assert(board.setSplit(&board, 32000, 0, 40));
    assert(mock.panAddr == vram + 32000);
    assert(mock.lastSplitPos == 41 && mock.splitYPos == 40);
    /* Cursor stays at display Y = 25 (bi.MouseY = -15, + splitypos 40 = 25) */
    assert(priv.bi.MouseY == -15 && mock.winCursorY == 25);

    /* Move cursor while split active */
    board.cursorMove(&board, 60, 70);
    assert(priv.bi.MouseY == 30 && mock.winCursorX == 60 && mock.winCursorY == 70);

    /* Disable split: restores splitypos = -1 and bi.MouseY = 70 */
    assert(board.setSplit(&board, 0, 0, 0));
    assert(mock.lastSplitPos == 0 && mock.splitYPos == -1);
    assert(priv.bi.MouseY == 70 && mock.winCursorY == 70);

    /* Mode change cleans up an active split */
    assert(board.setSplit(&board, 32000, 0, 30));
    assert(mock.splitYPos == 30);
    assert(board.setMode(&board, &m));
    assert(mock.splitYPos == -1 && priv.splitLine == 0);
}

static void test_overlay(void)
{
    struct PrismMode m;
    struct PrismOverlay o;
    setup_mock(RGBFF_R5G6B5PC | RGBFF_B8G8R8A8, BIF_BLITTER | BIF_VIDEOWINDOW);
    memset(&m, 0, sizeof(m));
    m.width = 160; m.height = 100; m.format = PF_RGB565LE;
    assert(board.setMode(&board, &m));

    /* rtg_pitch grants VRAM rows for PF_YUV_CGX (rounded to pairs), rejects others */
    assert(board.ops->pitch(&board, 64, 32, PF_YUV_CGX) == 128);
    assert(board.ops->pitch(&board, 63, 32, PF_YUV_CGX) == 128);
    assert(board.ops->pitch(&board, 64, 32, PF_YUV_P96) == 0);

    /* Reject unsupported YUV variant, too-small source, negative dstX, > mode size */
    memset(&o, 0, sizeof(o));
    o.srcOff = 40960; o.srcPitch = 128; o.srcW = 64; o.srcH = 32;
    o.srcFormat = PF_YUV_P96; o.screenBpp = 2;
    o.dstX = 10; o.dstY = 12; o.dstW = 80; o.dstH = 40;
    assert(!board.overlaySet(&board, &o));
    o.srcFormat = PF_YUV_CGX; o.srcW = 8;
    assert(!board.overlaySet(&board, &o));
    o.srcW = 200;
    assert(!board.overlaySet(&board, &o));
    o.srcW = 64; o.dstX = -1;
    assert(!board.overlaySet(&board, &o));
    o.dstX = 10; o.srcPitch = 127; /* odd pitch rejected */
    assert(!board.overlaySet(&board, &o));
    assert(mock.createCalls == 0);

    /* Valid 16-bit keyed overlay: CreateFeature + AllocBitMap shim */
    o.srcPitch = 128; o.keyed = 1; o.key[0] = 0x1f; o.key[1] = 0xf8;
    assert(board.overlaySet(&board, &o));
    assert(mock.createCalls == 1 && mock.setAttrCalls == 0 && mock.delCalls == 0);
    assert(mock.ovFmt == RGBFB_Y4U2V2 && mock.ovSrcW == 64 && mock.ovSrcH == 32);
    assert(mock.ovVram == vram + 40960 && mock.ovPitch == 128 && mock.ovRows == 32);
    assert(mock.ovX == 10 && mock.ovY == 12 && mock.ovW == 80 && mock.ovH == 40);
    assert(mock.ovOccl == 1 && mock.ovColor == 0x1ff8UL && mock.ovActive == 1);

    /* Move/resize updates in place via SetFeatureAttrs */
    o.dstX = 20; o.dstY = 24; o.dstW = 100; o.dstH = 50; o.keyed = 0;
    assert(board.overlaySet(&board, &o));
    assert(mock.createCalls == 1 && mock.setAttrCalls == 1 && mock.delCalls == 0);
    assert(mock.ovX == 20 && mock.ovY == 24 && mock.ovW == 100 && mock.ovH == 50 && mock.ovOccl == 0);

    /* Source change recreates via DeleteFeature + CreateFeature */
    o.srcOff = 45056;
    assert(board.overlaySet(&board, &o));
    assert(mock.delCalls == 1 && mock.createCalls == 2 && mock.ovVram == vram + 45056);

    /* 32-bit key packing */
    m.width = 120; m.height = 80; m.format = PF_BGRA32;
    assert(board.setMode(&board, &m)); /* mode change must tear down overlay */
    assert(mock.delCalls == 2 && !mock.ovCookie);
    o.srcOff = 40960; o.screenBpp = 4; o.keyed = 1;
    o.key[0] = 0x11; o.key[1] = 0x22; o.key[2] = 0x33; o.key[3] = 0x44;
    assert(board.overlaySet(&board, &o));
    assert(mock.createCalls == 3 && mock.ovColor == 0x11223344UL);

    /* Shutdown tears down active overlay */
    board.shutdown(&board);
    assert(mock.delCalls == 3 && !mock.ovCookie);
}

int main(void)
{
    test_formats_and_flags();
    test_nomask_default_and_15bit_rop();
    test_pitch_pixels();
    test_split_and_cursor();
    test_overlay();
    puts("UAEGFX driver: formats, fallbacks, autoscroll, split and overlay passed");
    return 0;
}
