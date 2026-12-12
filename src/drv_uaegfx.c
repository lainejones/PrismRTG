/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Stefan Reinauer
 * Copyright (C) 2026 Laine Jones */
/*
 * Native Prism UAE RTG candidate. Modern UAE exposes its host traps through
 * the emulator-resident uaegfx.card library. This driver binds that firmware
 * interface directly; it never loads a card file or calls the P96 adapter.
 * The shared P96 headers describe UAE's guest/host wire layout here.
 *
 * UAE retains BoardInfo and installs interrupt servers during InitCard.
 * The context and this task therefore stay resident until a machine reset.
 */
#include <exec/execbase.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <utility/tagitem.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#pragma pack(push, 2)
#include "p96sdk/boardinfo.h"
#pragma pack(pop)
#include "prismboard.h"
#include "cardcall.h"

/* GCC 13 otherwise overwrites the a0 argument in indirect tail calls. */
#pragma GCC optimize ("no-optimize-sibling-calls")
#include "rtg_ops.h"
#ifdef PRISM_DRIVER_MODULE
#include "driver_module.h"
#endif
_Static_assert(offsetof(struct BoardInfo, SetGC) == 294, "UAE BoardInfo ABI");
_Static_assert(offsetof(struct BoardInfo, SetSplitPosition) == 458, "UAE split ABI");
_Static_assert(offsetof(struct BoardInfo, AllocBitMap) == 506, "UAE overlay AllocBitMap ABI");
_Static_assert(offsetof(struct BoardInfo, CreateFeature) == 534, "UAE overlay Feature ABI");
_Static_assert(offsetof(struct BoardInfo, MouseImage) == 1390, "UAE sprite ABI");
_Static_assert(sizeof(struct CLUTEntry) == 3, "UAE palette ABI");
_Static_assert(offsetof(struct ModeInfo, PixelClock) == 44, "UAE mode ABI");
/* WinUAE and Amiberry take the shown bitmap's size from here in SetPanning */
_Static_assert(offsetof(struct BitMapExtra, Width) == 40, "UAE panning ABI");
_Static_assert(offsetof(struct BitMapExtra, Height) == 42, "UAE panning ABI");
/* WinUAE's CreateFeature reads BytesPerRow, Rows and Planes[0] from AllocBitMap's result */
_Static_assert(offsetof(struct BitMap, BytesPerRow) == 0, "UAE overlay BitMap pitch ABI");
_Static_assert(offsetof(struct BitMap, Rows) == 2, "UAE overlay BitMap rows ABI");
_Static_assert(offsetof(struct BitMap, Planes) == 8, "UAE overlay BitMap vram ABI");

/* Shared with the generic adapter: either path may claim UAE, never both. */
#define UAE_OWNER "prism.p96.card"

/* UAE's sprite source is 32 pixels wide (HIRESSPRITE, two words per plane);
 * WinUAE and Amiberry read up to 64 lines of it */
#define UAE_CURSOR_W 32
#define UAE_CURSOR_H CURSOR_SIZE

struct UAEPriv {
    struct BoardInfo bi;
    struct ModeInfo mode;
    struct BitMapExtra shown;   /* bi.BitMapExtra: the bitmap on display */
    struct BitMap ovBitMap;     /* returned by AllocBitMap shim for CreateFeature */
    struct Library *firmware;
    struct SignalSemaphore owner;
    STRPTR tooltypes[1];
    UBYTE pf[5];                /* preferred format per byte depth (1..4) */
    UBYTE pf15;                 /* enabled 15-bit format, or PF_COUNT */
    UWORD pitchPixels;          /* virtual row width in pixels (autoscroll/span) */
    UWORD splitLine;            /* active hardware split line (0 = off) */
    WORD  cursorX, cursorY;     /* last display-global cursor position */
    BOOL  cursorValid;
    APTR  ovHandle;             /* active SFT_MEMORYWINDOW feature cookie */
    ULONG ovSrcOff;
    UWORD ovSrcPitch, ovSrcW, ovSrcH;
    UWORD sprite[4 + UAE_CURSOR_H * 4];
    BOOL initialized, modeSet;
};
static struct UAEPriv *resident;

static const RGBFTYPE wireformat[PF_COUNT] = {
    RGBFB_CLUT, RGBFB_R5G6B5, RGBFB_R5G6B5PC, RGBFB_R5G5B5,
    RGBFB_R5G5B5PC, RGBFB_R8G8B8, RGBFB_B8G8R8, RGBFB_A8R8G8B8,
    RGBFB_B8G8R8A8, RGBFB_R8G8B8A8, RGBFB_B5G6R5PC, RGBFB_B5G5R5PC
};
static BOOL is15bit(UBYTE pf)
{
    return pf == PF_RGB555BE || pf == PF_RGB555LE || pf == PF_BGR555LE;
}
static UBYTE bytes(UBYTE pf)
{
    return pf == PF_CLUT8 ? 1 : pf == PF_RGB24 || pf == PF_BGR24 ? 3 :
           pf == PF_ARGB32 || pf == PF_BGRA32 || pf == PF_RGBA32 ? 4 : 2;
}

static ULONG uae_pitch(struct PrismBoard *b, UWORD w, UWORD h, UBYTE bpp)
{
    struct UAEPriv *p = b->priv;
    ULONG pitch = (ULONG)w * bpp;
    if (!w || !h || !bpp || bpp > 4 || p->pf[bpp] == PF_COUNT ||
        w > b->maxWidth || h > b->maxHeight || pitch > 32767)
        return 0;
    return pitch;
}

static BOOL uae_check(struct PrismBoard *b, struct PrismMode *m)
{
    struct UAEPriv *p = b->priv;
    UBYTE bpp, type;
    UWORD rowPixels;
    if (m->format >= PF_COUNT || !(b->formats & PF_BIT(m->format)) ||
        (m->refresh && m->refresh != 60)) return FALSE;
    if (m->pitchPixels && m->pitchPixels < m->width) return FALSE;
    rowPixels = m->pitchPixels ? m->pitchPixels : m->width;
    bpp = bytes(m->format);
    type = bpp == 1 ? CHUNKY : bpp == 2 ? HICOLOR : bpp == 3 ? TRUECOLOR : TRUEALPHA;
    /* The card's largest size per format - unless it is the old UAE core's
     * built-in default (640x480 for every chunky format, 320x240 planar),
     * which FS-UAE 3.1 still answers with: there every size above 640x480
     * vanished (issue #21), while the same card shows them all. Such an
     * answer says nothing; the memory and the 8192 cap decide instead. */
    if (p->bi.MaxHorResolution[type] > 640 || p->bi.MaxVerResolution[type] > 480) {
        if (m->width > p->bi.MaxHorResolution[type] ||
            m->height > p->bi.MaxVerResolution[type]) return FALSE;
    }
    m->bytesPerRow = uae_pitch(b, rowPixels, m->height, bpp);
    if (!m->bytesPerRow || m->bytesPerRow * m->height > b->vramSize) return FALSE;
    m->refresh = 60;
    return TRUE;
}

/* WinUAE's and Amiberry's SetPanning take the virtual width and height -
 * and from them the row length - from bi->BitMapExtra, not from d0. Left
 * NULL, they read exception vectors at 0x28 and the display comes out with
 * the wrong stride (found by Dimitris Panokostas, PR #5). */
static void uae_pan(struct PrismBoard *b, ULONG offset)
{
    struct UAEPriv *p = b->priv;
    struct BitMapExtra *x = &p->shown;
    UWORD rowPixels = p->pitchPixels ? p->pitchPixels : p->mode.Width;
    p->bi.XOffset = p->bi.YOffset = 0;
    memset(x, 0, sizeof(*x));
    x->BoardInfo = &p->bi;
    x->Width = rowPixels;
    x->Height = p->mode.Height;
    x->RenderInfo.Memory = b->vram + offset;
    x->RenderInfo.BytesPerRow = (ULONG)rowPixels * ((p->mode.Depth + 7) / 8);
    x->RenderInfo.RGBFormat = p->bi.RGBFormat;
    p->bi.BitMapExtra = x;
    p->bi.SetPanning(&p->bi, b->vram + offset, rowPixels, p->mode.Height,
                     0, 0, p->bi.RGBFormat);
}

static void uae_overlay_off_priv(struct UAEPriv *p)
{
    struct BoardInfo *bi = &p->bi;
    if (!p->ovHandle) return;
    if (bi->DeleteFeature)
        bi->DeleteFeature(bi, p->ovHandle, SFT_MEMORYWINDOW);
    p->ovHandle = NULL;
    p->ovBitMap.Planes[0] = NULL;
}
static void uae_overlay_off(struct PrismBoard *b)
{
    uae_overlay_off_priv(b->priv);
}

static void uae_split_off_priv(struct UAEPriv *p)
{
    struct BoardInfo *bi = &p->bi;
    if (!p->splitLine) return;
    p->splitLine = 0;
    if (bi->SetSplitPosition)
        bi->SetSplitPosition(bi, 0);
}

static BOOL uae_mode(struct PrismBoard *b, struct PrismMode *m)
{
    struct UAEPriv *p = b->priv;
    struct BoardInfo *bi = &p->bi;
    struct ModeInfo *mi = &p->mode;
    if (!uae_check(b, m)) return FALSE;
    uae_overlay_off_priv(p);
    uae_split_off_priv(p);
    if (bi->SetInterrupt) bi->SetInterrupt(bi, FALSE);
    if (p->modeSet && bi->SetSprite) bi->SetSprite(bi, FALSE, bi->RGBFormat);
    p->cursorValid = FALSE;
    bi->SetDisplay(bi, FALSE);
    memset(mi, 0, sizeof(*mi));
    mi->Active = 1; mi->Width = m->width; mi->Height = m->height;
    mi->Depth = is15bit(m->format) ? 15 : bytes(m->format) * 8;
    p->pitchPixels = m->pitchPixels ? m->pitchPixels : m->width;
    /* UAE uses virtual timings. No physical PLL or monitor is programmed. */
    mi->HorTotal = m->width + 8; mi->VerTotal = m->height + 8;
    mi->HorBlankSize = mi->VerBlankSize = 8;
    mi->HorSyncStart = mi->VerSyncStart = 2;
    mi->HorSyncSize = mi->VerSyncSize = 2;
    mi->PixelClock = (ULONG)mi->HorTotal * mi->VerTotal * 60;
    bi->ModeInfo = mi; bi->Depth = mi->Depth;
    bi->RGBFormat = wireformat[m->format]; bi->Border = TRUE;
    bi->SetGC(bi, mi, TRUE);
    bi->SetDAC(bi, 0, bi->RGBFormat);
    if (bi->SetSprite) bi->SetSprite(bi, FALSE, bi->RGBFormat);
    uae_pan(b, 0);
    bi->SetDisplay(bi, TRUE);
    p->modeSet = TRUE;
    return TRUE;
}

static void uae_palette(struct PrismBoard *b, UWORD first, UWORD count, const UBYTE *rgb)
{
    struct BoardInfo *bi = &((struct UAEPriv *)b->priv)->bi;
    if (first >= 256) return;
    if (count > 256 - first) count = 256 - first;
    memcpy(&bi->CLUT[first], rgb, count * 3);
    bi->SetColorArray(bi, first, count);
}

static void uae_switch(struct PrismBoard *b, BOOL on)
{
    struct BoardInfo *bi = &((struct UAEPriv *)b->priv)->bi;
    bi->SetSwitch(bi, on);
}
static void uae_vblank(struct PrismBoard *b)
{
    (void)b;
    /* UAE's WaitVerticalSync vector is an RTS, not a real wait. */
    WaitTOF();
}

/* UAE traps are synchronous. When an accelerated operation is declined,
 * its ROM stub calls these defaults with the original register arguments. */
static UBYTE wirebytes(RGBFTYPE f)
{
    return f == RGBFB_CLUT ? 1 : f == RGBFB_R8G8B8 || f == RGBFB_B8G8R8 ? 3 :
           f == RGBFB_A8R8G8B8 || f == RGBFB_B8G8R8A8 || f == RGBFB_R8G8B8A8 ? 4 : 2;
}
static ULONG pen24(ULONG pen, UBYTE bpp)
{
    return bpp == 3 ? ((pen & 255) << 16) | (pen & 0xff00) | ((pen >> 16) & 255) : pen;
}
static void fill_default(struct BoardInfo *bi __asm("a0"), struct RenderInfo *ri __asm("a1"),
                         WORD x __asm("d0"), WORD y __asm("d1"), WORD w __asm("d2"),
                         WORD h __asm("d3"), ULONG pen __asm("d4"), UBYTE mask __asm("d5"),
                         RGBFTYPE f __asm("d7"))
{
    UBYTE bpp = wirebytes(f), k;
    WORD xx, yy;
    (void)bi;
    pen = pen24(pen, bpp);
    for (yy = 0; yy < h; yy++) for (xx = 0; xx < w; xx++) {
        UBYTE *d = (UBYTE *)ri->Memory + (LONG)(y+yy)*ri->BytesPerRow + (LONG)(x+xx)*bpp;
        if (bpp == 1) *d = (*d & ~mask) | (pen & mask);
        else for (k = 0; k < bpp; k++) d[k] = pen >> (8*(bpp-k-1));
    }
}
static void copy_default(struct BoardInfo *bi __asm("a0"), struct RenderInfo *ri __asm("a1"),
                         WORD sx __asm("d0"), WORD sy __asm("d1"), WORD dx __asm("d2"),
                         WORD dy __asm("d3"), WORD w __asm("d4"), WORD h __asm("d5"),
                         UBYTE mask __asm("d6"), RGBFTYPE f __asm("d7"))
{
    UBYTE bpp = wirebytes(f);
    LONG row = dy > sy ? h-1 : 0, step = dy > sy ? -1 : 1, n;
    (void)bi;
    /* Prism only requests unmasked copies. */
    (void)mask;
    if (w <= 0 || h <= 0) return;
    for (n = 0; n < h; n++, row += step)
        memmove((UBYTE *)ri->Memory + (dy+row)*ri->BytesPerRow + (LONG)dx*bpp,
                (UBYTE *)ri->Memory + (sy+row)*ri->BytesPerRow + (LONG)sx*bpp,
                (ULONG)w*bpp);
}
static RGBFTYPE uae_blit_format(struct UAEPriv *p, UBYTE bpp)
{
    if (bpp == 1) return RGBFB_CLUT;
    if (bpp == 2 && p->modeSet && wirebytes(p->bi.RGBFormat) == 2)
        return p->bi.RGBFormat;
    return wireformat[p->pf[bpp]];
}
static void uae_fill(struct PrismBoard *b, ULONG off, ULONG pitch, UBYTE bpp,
                     UWORD x, UWORD y, UWORD w, UWORD h, ULONG pen)
{
    struct UAEPriv *p = b->priv;
    RGBFTYPE f = uae_blit_format(p, bpp);
    struct RenderInfo ri = { b->vram + off, pitch, 0, f };
    /* Byte clears remain valid even when UAE's CLUT mode is disabled. */
    p->bi.FillRect(&p->bi, &ri, x, y, w, h, pen24(pen, bpp), 255, f);
}
static void uae_copy(struct PrismBoard *b, ULONG off, ULONG pitch, UBYTE bpp,
                     UWORD sx, UWORD sy, UWORD dx, UWORD dy, UWORD w, UWORD h)
{
    struct UAEPriv *p = b->priv;
    RGBFTYPE f = uae_blit_format(p, bpp);
    struct RenderInfo ri = { b->vram + off, pitch, 0, f };
    p->bi.BlitRect(&p->bi, &ri, sx, sy, dx, dy, w, h, 255, f);
}

/* Between two VRAM areas (an off-screen bitmap to the window) with the
 * host's BlitRectNoMaskComplete, as bytes (CLUT); minterm 12 = copy */
static void uae_between(struct PrismBoard *b, ULONG src, ULONG spitch, ULONG dst,
                        ULONG dpitch, UWORD wbytes, UWORD h)
{
    struct UAEPriv *p = b->priv;
    struct RenderInfo s = { b->vram + src, spitch, 0, RGBFB_CLUT };
    struct RenderInfo d = { b->vram + dst, dpitch, 0, RGBFB_CLUT };
    p->bi.BlitRectNoMaskComplete(&p->bi, &s, &d, 0, 0, 0, 0, wbytes, h, 12, RGBFB_CLUT);
}

static void uae_cursor_image(struct PrismBoard *b, const UBYTE *img, const UBYTE *rgb)
{
    struct UAEPriv *p = b->priv;
    struct BoardInfo *bi = &p->bi;
    UWORD x, y;
    bi->Flags = (bi->Flags & ~BIF_BIGSPRITE) | BIF_HIRESSPRITE;
    bi->MouseWidth = UAE_CURSOR_W; bi->MouseHeight = UAE_CURSOR_H;
    memset(p->sprite, 0, sizeof(p->sprite));
    for (y = 0; y < UAE_CURSOR_H; y++) for (x = 0; x < UAE_CURSOR_W; x++) {
        UBYTE pen = img[y*CURSOR_SIZE+x];
        if (pen & 1) p->sprite[4+4*y+x/16] |= 0x8000 >> (x & 15);
        if (pen & 2) p->sprite[6+4*y+x/16] |= 0x8000 >> (x & 15);
    }
    for (x = 0; x < 3; x++) {
        bi->CLUT[17+x].Red = rgb[3*x]; bi->CLUT[17+x].Green = rgb[3*x+1];
        bi->CLUT[17+x].Blue = rgb[3*x+2];
        bi->SetSpriteColor(bi, x, rgb[3*x], rgb[3*x+1], rgb[3*x+2], bi->RGBFormat);
    }
    bi->SetSpriteImage(bi, bi->RGBFormat);
}
static void uae_cursor_show(struct PrismBoard *b, BOOL on)
{
    struct BoardInfo *bi = &((struct UAEPriv *)b->priv)->bi;
    bi->SetSprite(bi, on, bi->RGBFormat);
}
/* WinUAE adds splitypos to MouseY inside SetSpritePosition (expecting
 * coordinates relative to the lower split screen). Prism passes display-global
 * coordinates, so subtract splitLine here and re-push when the split moves. */
static void uae_cursor_move(struct PrismBoard *b, WORD x, WORD y)
{
    struct UAEPriv *p = b->priv;
    struct BoardInfo *bi = &p->bi;
    WORD my = y - (WORD)p->splitLine;
    p->cursorX = x; p->cursorY = y; p->cursorValid = TRUE;
    bi->MouseX = x; bi->MouseY = my;
    bi->SetSpritePosition(bi, x, my, bi->RGBFormat);
}

/* Hardware screen-drag split (WinUAE SetSplitPosition): pos = 0 disables
 * split (splitypos = -1); pos = line + 1 shows scanlines 0..line-1 from the
 * SetPanning address and scanlines line..height-1 from VRAM offset 0. */
static BOOL uae_set_split(struct PrismBoard *b, ULONG top, ULONG bottom, UWORD line)
{
    struct UAEPriv *p = b->priv;
    struct BoardInfo *bi = &p->bi;
    if (!p->modeSet || !bi->SetSplitPosition) return FALSE;
    if (!line) {
        if (p->splitLine) {
            p->splitLine = 0;
            bi->SetSplitPosition(bi, 0);
            if (p->cursorValid && bi->SetSpritePosition)
                uae_cursor_move(b, p->cursorX, p->cursorY);
        }
        return TRUE;
    }
    if (bottom || line >= p->mode.Height || line >= 32767) return FALSE;
    uae_pan(b, top);
    p->splitLine = line;
    bi->SetSplitPosition(bi, (WORD)(line + 1));
    if (p->cursorValid && bi->SetSpritePosition)
        uae_cursor_move(b, p->cursorX, p->cursorY);
    return TRUE;
}

/* WinUAE's CreateFeature/DeleteFeature call bi->AllocBitMap / bi->FreeBitMap
 * and read BytesPerRow (+0), Rows (+2) and VRAM pointer (+8) from the returned
 * BitMap. Point directly at Prism's already-allocated VRAM overlay surface. */
static struct BitMap *uae_alloc_bitmap(struct BoardInfo *bi __asm("a0"),
    ULONG w __asm("d0"), ULONG h __asm("d1"), struct TagItem *tags __asm("a1"))
{
    struct UAEPriv *p = (struct UAEPriv *)bi;
    (void)w; (void)h; (void)tags;
    return p->ovBitMap.Planes[0] ? &p->ovBitMap : NULL;
}
static BOOL uae_free_bitmap(struct BoardInfo *bi __asm("a0"),
    struct BitMap *bm __asm("a1"), struct TagItem *tags __asm("a2"))
{
    struct UAEPriv *p = (struct UAEPriv *)bi;
    (void)tags;
    if (bm == &p->ovBitMap) p->ovBitMap.Planes[0] = NULL;
    return TRUE;
}

/* Hardware YUV video overlay (WinUAE SFT_MEMORYWINDOW, RGBFB_Y4U2V2 = Y0 U Y1 V
 * BT.601 limited range = PF_YUV_CGX). Enforces the stricter Windows bounds
 * (16 <= src <= mode size, non-negative dstX/dstY) so both backends behave alike. */
static BOOL uae_overlay_set(struct PrismBoard *b, const struct PrismOverlay *o)
{
    struct UAEPriv *p = b->priv;
    struct BoardInfo *bi = &p->bi;
    struct TagItem tags[12];
    ULONG minRow, key = 0;
    UWORD n = 0;
    if (!p->modeSet || !bi->CreateFeature || !bi->SetFeatureAttrs || !bi->DeleteFeature)
        return FALSE;
    if (o->srcFormat != PF_YUV_CGX || (o->screenBpp != 2 && o->screenBpp != 4))
        return FALSE;
    if (o->srcW < 16 || o->srcH < 16 || o->srcW > 4096 || o->srcH > 4096 ||
        o->srcW > p->mode.Width || o->srcH > p->mode.Height)
        return FALSE;
    if (o->dstW <= 0 || o->dstH <= 0 || o->dstX < 0 || o->dstY < 0 ||
        o->dstX >= p->mode.Width || o->dstY >= p->mode.Height)
        return FALSE;
    minRow = (((ULONG)o->srcW + 1) & ~1UL) * 2;
    if ((o->srcPitch & 1) || o->srcPitch < minRow || o->srcOff > b->vramSize ||
        (ULONG)o->srcPitch * o->srcH > b->vramSize - o->srcOff)
        return FALSE;
    if (o->keyed) {
        if (o->screenBpp == 4)
            key = ((ULONG)o->key[0] << 24) | ((ULONG)o->key[1] << 16) |
                  ((ULONG)o->key[2] << 8) | o->key[3];
        else
            key = ((ULONG)o->key[0] << 8) | o->key[1];
    }
    if (p->ovHandle && (o->srcOff != p->ovSrcOff || o->srcPitch != p->ovSrcPitch ||
        o->srcW != p->ovSrcW || o->srcH != p->ovSrcH))
        uae_overlay_off_priv(p);
    if (!p->ovHandle) {
        memset(&p->ovBitMap, 0, sizeof(p->ovBitMap));
        p->ovBitMap.BytesPerRow = o->srcPitch;
        p->ovBitMap.Rows = o->srcH;
        p->ovBitMap.Depth = 16;
        p->ovBitMap.Planes[0] = b->vram + o->srcOff;
        tags[n].ti_Tag = FA_SourceWidth;  tags[n++].ti_Data = o->srcW;
        tags[n].ti_Tag = FA_SourceHeight; tags[n++].ti_Data = o->srcH;
        tags[n].ti_Tag = FA_Format;       tags[n++].ti_Data = RGBFB_Y4U2V2;
        tags[n].ti_Tag = FA_Left;         tags[n++].ti_Data = (ULONG)(LONG)o->dstX;
        tags[n].ti_Tag = FA_Top;          tags[n++].ti_Data = (ULONG)(LONG)o->dstY;
        tags[n].ti_Tag = FA_Width;        tags[n++].ti_Data = (ULONG)(LONG)o->dstW;
        tags[n].ti_Tag = FA_Height;       tags[n++].ti_Data = (ULONG)(LONG)o->dstH;
        tags[n].ti_Tag = FA_Occlusion;    tags[n++].ti_Data = o->keyed ? 1 : 0;
        tags[n].ti_Tag = FA_Color;        tags[n++].ti_Data = key;
        tags[n].ti_Tag = FA_Active;       tags[n++].ti_Data = 1;
        tags[n].ti_Tag = TAG_DONE;        tags[n++].ti_Data = 0;
        p->ovHandle = bi->CreateFeature(bi, SFT_MEMORYWINDOW, tags);
        if (!p->ovHandle) {
            p->ovBitMap.Planes[0] = NULL;
            return FALSE;
        }
        p->ovSrcOff = o->srcOff; p->ovSrcPitch = o->srcPitch;
        p->ovSrcW = o->srcW;     p->ovSrcH = o->srcH;
        return TRUE;
    }
    tags[n].ti_Tag = FA_Left;      tags[n++].ti_Data = (ULONG)(LONG)o->dstX;
    tags[n].ti_Tag = FA_Top;       tags[n++].ti_Data = (ULONG)(LONG)o->dstY;
    tags[n].ti_Tag = FA_Width;     tags[n++].ti_Data = (ULONG)(LONG)o->dstW;
    tags[n].ti_Tag = FA_Height;    tags[n++].ti_Data = (ULONG)(LONG)o->dstH;
    tags[n].ti_Tag = FA_Occlusion; tags[n++].ti_Data = o->keyed ? 1 : 0;
    tags[n].ti_Tag = FA_Color;     tags[n++].ti_Data = key;
    tags[n].ti_Tag = FA_Active;    tags[n++].ti_Data = 1;
    tags[n].ti_Tag = TAG_DONE;     tags[n++].ti_Data = 0;
    bi->SetFeatureAttrs(bi, p->ovHandle, SFT_MEMORYWINDOW, tags);
    return TRUE;
}

static void quiet(struct UAEPriv *p)
{
    if (!p->initialized) return;
    uae_overlay_off_priv(p);
    uae_split_off_priv(p);
    if (p->bi.SetInterrupt) p->bi.SetInterrupt(&p->bi, FALSE);
    if (p->modeSet) {
        if (p->bi.SetSprite) p->bi.SetSprite(&p->bi, FALSE, p->bi.RGBFormat);
        p->bi.SetSwitch(&p->bi, FALSE);
    }
}
static void uae_shutdown(struct PrismBoard *b) { quiet(b->priv); }
static void soft_interrupt(void) { __asm__ volatile ("moveq #0,%%d0" : : : "d0"); }

/* By hand: NewMinList() is exec V45 (OS 3.2), and Prism runs on 3.1 */
static void init_list(struct MinList *l)
{
    l->mlh_Head = (struct MinNode *)&l->mlh_Tail;
    l->mlh_Tail = NULL;
    l->mlh_TailPred = (struct MinNode *)&l->mlh_Head;
}

static void uae_init_boardinfo(struct UAEPriv *p, struct Library *lib)
{
    struct BoardInfo *bi = &p->bi;
    extern struct Library *UtilityBase;
    p->firmware = lib;
    bi->ExecBase = SysBase; bi->UtilBase = UtilityBase;
    bi->CardBase = (struct CardBase *)lib;
    InitSemaphore(&bi->BoardLock);
    init_list(&bi->ResolutionsList);
    init_list(&bi->SpecialFeatures);
    init_list(&bi->BitMapList);
    init_list(&bi->MemList);
    init_list(&bi->WaitQ);
    bi->SoftInterrupt.is_Node.ln_Type = NT_INTERRUPT;
    bi->SoftInterrupt.is_Node.ln_Name = (STRPTR)"Prism UAE RTG";
    bi->SoftInterrupt.is_Data = bi; bi->SoftInterrupt.is_Code = soft_interrupt;
    bi->BlitPlanar2ChunkyDefault = rtg_planar_chunky;
    bi->BlitPlanar2DirectDefault = rtg_planar_direct;
    /* rtg_expand uses the card's BlitTemplate only when a default exists
     * for it to fall back on; without this line every string was drawn
     * on the CPU (five times slower than through the P96 adapter) */
    bi->BlitTemplateDefault = rtg_template_default;
    bi->BlitRectNoMaskCompleteDefault = rtg_blit_nomask_default;
    bi->AllocBitMap = uae_alloc_bitmap;
    bi->FreeBitMap = uae_free_bitmap;
    bi->MouseImage = p->sprite;
    bi->FillRectDefault = fill_default; bi->BlitRectDefault = copy_default;
}

static UBYTE pick_format(UWORD rgbFormats, const UBYTE *list, UBYTE count)
{
    UBYTE i;
    for (i = 0; i < count; i++)
        if (rgbFormats & (1UL << wireformat[list[i]]))
            return list[i];
    return PF_COUNT;
}

static BOOL uae_attach(struct UAEPriv *p, struct PrismBoard *b)
{
    static const UBYTE f8[]  = { PF_CLUT8 };
    static const UBYTE f15[] = { PF_RGB555BE, PF_BGR555LE, PF_RGB555LE };
    static const UBYTE f16[] = { PF_RGB565BE, PF_BGR565LE, PF_RGB565LE };
    static const UBYTE f24[] = { PF_BGR24, PF_RGB24 };
    static const UBYTE f32[] = { PF_BGRA32, PF_ARGB32, PF_RGBA32 };
    struct BoardInfo *bi = &p->bi;
    UBYTE pf16;
    if (!bi->MemoryBase || bi->MemorySize < 65536 || !bi->SetGC || !bi->SetDAC ||
        !bi->SetPanning || !bi->SetColorArray || !bi->SetSwitch || !bi->SetDisplay) {
        puts("PrismD: incomplete UAE RTG firmware interface"); return FALSE;
    }
    memset(b, 0, sizeof(*b));
    memset(p->pf, PF_COUNT, sizeof(p->pf));
    p->pf[1] = pick_format(bi->RGBFormats, f8,  sizeof(f8));
    p->pf15  = pick_format(bi->RGBFormats, f15, sizeof(f15));
    pf16     = pick_format(bi->RGBFormats, f16, sizeof(f16));
    p->pf[2] = pf16 != PF_COUNT ? pf16 : p->pf15;
    p->pf[3] = pick_format(bi->RGBFormats, f24, sizeof(f24));
    p->pf[4] = pick_format(bi->RGBFormats, f32, sizeof(f32));
    if (p->pf[1] != PF_COUNT) b->formats |= PF_BIT(p->pf[1]);
    if (p->pf15  != PF_COUNT) b->formats |= PF_BIT(p->pf15);
    if (pf16     != PF_COUNT) b->formats |= PF_BIT(pf16);
    if (p->pf[3] != PF_COUNT) b->formats |= PF_BIT(p->pf[3]);
    if (p->pf[4] != PF_COUNT) b->formats |= PF_BIT(p->pf[4]);
    if (!b->formats) { puts("PrismD: UAE has no enabled Prism pixel formats"); return FALSE; }
    if (!rtg_probe_planar(bi, b->formats)) bi->BlitPlanar2Direct = rtg_planar_direct;
    puts(bi->BlitPlanar2Direct == rtg_planar_direct ?
        "PrismD: UAE planar copies use CPU fallback" : "PrismD: UAE planar copies use host hook");
    b->ops = &rtg_ops;
    b->priv = p; b->name = "UAE (native)";
    b->vram = bi->MemoryBase; b->vramSize = bi->MemorySize;
    b->maxWidth = b->maxHeight = 8192;
    printf("PrismD: UAE card says at most %ux%u (16-bit)%s\n", bi->MaxHorResolution[HICOLOR],
           bi->MaxVerResolution[HICOLOR],
           bi->MaxHorResolution[HICOLOR] > 640 || bi->MaxVerResolution[HICOLOR] > 480 ? "" :
           " - the old UAE default, not used as a limit");
    b->checkMode = uae_check; b->setMode = uae_mode;
    b->bytesPerRow = uae_pitch; b->setDisplayStart = uae_pan;
    b->setPalette = uae_palette; b->setSwitch = uae_switch;
    b->waitVBlank = uae_vblank; b->shutdown = uae_shutdown;
    if (!(bi->Flags & BIF_NOBLITTER)) {
        if (bi->FillRect) { b->fillRect = uae_fill; b->flags |= PBF_BLIT_24 | PBF_BLIT_32; }
        if (bi->BlitRect) b->copyRect = uae_copy;
        if (bi->BlitRectNoMaskComplete &&
            bi->BlitRectNoMaskComplete != bi->BlitRectNoMaskCompleteDefault)
            b->copyBetween = uae_between;
        b->blitMaxBytes = b->blitMaxRows = 32767;
        b->blitMaxPitch = 32767;
    }
    if ((bi->Flags & BIF_HARDWARESPRITE) && bi->SetSprite && bi->SetSpriteImage &&
        bi->SetSpritePosition && bi->SetSpriteColor) {
        b->cursorImage = uae_cursor_image; b->cursorShow = uae_cursor_show;
        b->cursorMove = uae_cursor_move; b->flags |= PBF_HW_CURSOR;
        b->cursorW = UAE_CURSOR_W; b->cursorH = UAE_CURSOR_H;
    } else puts("PrismD: UAE has no hardware cursor; using software pointer");
    if ((bi->Flags & BIF_VGASCREENSPLIT) && bi->SetSplitPosition)
        b->setSplit = uae_set_split;
    if ((bi->Flags & BIF_VIDEOWINDOW) && bi->CreateFeature &&
        bi->SetFeatureAttrs && bi->DeleteFeature) {
        b->overlaySet = uae_overlay_set;
        b->overlayOff = uae_overlay_off;
    }
    return TRUE;
}

BOOL UAEGFX_Probe(struct PrismBoard *b)
{
    struct UAEPriv *p;
    struct BoardInfo *bi;
    struct Library *lib;
    BOOL busy;
    /* Checking the live library list first prevents a disk driver load. */
    Forbid();
    lib = (struct Library *)FindName(&SysBase->LibList, "uaegfx.card");
    busy = FindSemaphore(UAE_OWNER) != NULL;
    if (lib && !busy && lib->lib_Version >= 3 && lib->lib_NegSize >= 36 &&
        lib->lib_IdString && !strncmp(lib->lib_IdString, "UAE Graphics Card", 17))
        lib = OpenLibrary("uaegfx.card", 0);
    else lib = NULL;
    Permit();
    if (!lib) {
        puts("PrismD: UAEGFX needs unclaimed emulator-resident uaegfx.card firmware");
        return FALSE;
    }
    p = AllocVec(sizeof(*p), MEMF_PUBLIC | MEMF_CLEAR);
    if (!p) { CloseLibrary(lib); return FALSE; }
    uae_init_boardinfo(p, lib);
    bi = &p->bi;
    InitSemaphore(&p->owner);
    p->owner.ss_Link.ln_Name = (STRPTR)UAE_OWNER;
    Forbid();
    busy = FindSemaphore(UAE_OWNER) != NULL;
    if (!busy) AddSemaphore(&p->owner);
    Permit();
    if (busy) { CloseLibrary(lib); FreeVec(p); return FALSE; }
    /* UAE writes its retained BoardInfo pointer even if FindCard fails.
     * Keep the context from this point onward, including error paths. */
    resident = p;
    if (!card_FindCard(lib, bi, NULL)) {
        puts("PrismD: UAE RTG memory is unavailable or already claimed");
        return FALSE;
    }
    p->initialized = card_InitCard(lib, bi, p->tooltypes);
    if (!p->initialized) { puts("PrismD: UAE RTG initialization failed"); return FALSE; }
    if (bi->SetInterrupt) bi->SetInterrupt(bi, FALSE);
    return uae_attach(p, b);
}

void UAEGFX_KeepResident(void)
{
    if (!resident) return;
    quiet(resident);
    puts("PrismD: UAE RTG context remains resident until reboot");
    fflush(stdout);
#ifdef PRISM_DRIVER_MODULE
    /* The loader may release its output only after our last diagnostic. */
    {
        extern void driver_module_done(void);
        driver_module_done();
    }
#endif
    for (;;) Wait(SIGBREAKF_CTRL_C);
}

/* ---- as a loadable module (driver_module.c) --------------------------- */
#ifdef PRISM_DRIVER_MODULE
BOOL driver_probe(struct PrismBoard *b, const struct PrismDriverConfig *config)
{
    return UAEGFX_Probe(b);
}
void driver_retain(void)
{
    UAEGFX_KeepResident();
}
#endif
