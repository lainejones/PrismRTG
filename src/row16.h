/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/* Rows of RGB source pixels converted to a 15/16-bit format, and back.
 * Included by cgx.c and by its test (tests/row16.c); needs prismint.h. */
#ifndef ROW16_H
#define ROW16_H

/* The source is RGB bytes (red at s[ro], green at s[go], blue at s[bo], sb
 * bytes a pixel; the three follow each other, or are one byte for grey) or,
 * with a table, one byte a pixel looked up as 0x..RRGGBB. One loop per
 * destination format, so that the format is a constant inside it.
 *
 * Two neighbouring bytes are read as one word (any address is fine on a
 * 68020 and up), which then holds a colour in the bits next to its field and
 * green next to its own: a shift and a mask each. rgb16's three byte reads
 * took a 68060 60 us a row of 200 and a 68030 380; this takes 43 and 290. */
/* The big-endian formats from a source with blue first; no board has these
 * (row_from_rgb in cgx.c). ro is then the first byte, blue. */
#define R16_565BE_BLUE 0xfe
#define R16_555BE_BLUE 0xfd
#define R16_555(F) ((F) == PF_RGB555BE || (F) == PF_RGB555LE || (F) == PF_BGR555LE || (F) == R16_555BE_BLUE)
#define R16_BGR(F) ((F) == PF_BGR565LE || (F) == PF_BGR555LE || (F) == R16_565BE_BLUE || (F) == R16_555BE_BLUE)
#define R16_BE(F)  ((F) == PF_RGB565BE || (F) == PF_RGB555BE || (F) == R16_565BE_BLUE || (F) == R16_555BE_BLUE)
/* top: the first colour in the bits of its field; mid: green in its own;
 * low: the last colour's byte */
#define R16_PUT(F, top, mid, low) do { \
        UWORD v = (UWORD)((top) & mtop) | (UWORD)((mid) & mmid) | (UWORD)((UWORD)(low) >> 3); \
        *w++ = R16_BE(F) ? v : (UWORD)(v << 8 | v >> 8); } while (0)
#define R16_RG(F, rg, b) \
        R16_PUT(F, R16_555(F) ? (rg) >> 1 : (rg), R16_555(F) ? (rg) << 2 : (rg) << 3, b)
#define R16_GB(F, gb, r) \
        R16_PUT(F, R16_555(F) ? (gb) << 7 : (gb) << 8, R16_555(F) ? (gb) >> 6 : (gb) >> 5, r)

static void row_to_16(UBYTE fmt, const UBYTE *s, UBYTE sb, UBYTE ro, UBYTE go, UBYTE bo,
                      const ULONG *tab, UWORD *w, WORD n)
{
    UWORD *e = w + n, mtop, mmid;
    LONG step = sb;
    if (n <= 0)
        return;
    s += ro;
/* the empty asm keeps the masks in registers; gcc puts them in every
 * instruction otherwise, slower on both a 68030 and a 68060 */
#define L16(F) case F: \
        mtop = R16_555(F) ? 0x7c00 : 0xf800; \
        mmid = R16_555(F) ? 0x03e0 : 0x07e0; \
        __asm("" : "+d"(mtop), "+d"(mmid)); \
        if (tab) do { \
            ULONG c = tab[*s++]; \
            if (R16_BGR(F)) R16_GB(F, (UWORD)c, (UBYTE)(c >> 16)); \
            else { UWORD rg = c >> 8; R16_RG(F, rg, (UBYTE)c); } \
        } while (w != e); \
        else if (go == ro) do {                         /* grey */ \
            UWORD g = *s; \
            s += step; \
            R16_PUT(F, R16_555(F) ? g << 7 : g << 8, R16_555(F) ? g << 2 : g << 3, g); \
        } while (w != e); \
        else do { \
            if (R16_BGR(F)) { UWORD gb = *(const UWORD *)(s + 1); R16_GB(F, gb, s[0]); } \
            else { UWORD rg = *(const UWORD *)s; R16_RG(F, rg, s[2]); } \
            s += step; \
        } while (w != e); \
        break;
    switch (fmt) {
    L16(PF_RGB565BE) L16(PF_RGB565LE) L16(PF_BGR565LE)
    L16(PF_RGB555BE) L16(PF_RGB555LE) L16(PF_BGR555LE)
    L16(R16_565BE_BLUE) L16(R16_555BE_BLUE)
    }
#undef L16
}
#undef R16_555
#undef R16_BGR
#undef R16_BE
#undef R16_PUT
#undef R16_RG
#undef R16_GB

/* n 15/16-bit pixels to 0x00RRGGBB, as rgb32 gives them. Every bit of the
 * result comes from one bit of the pixel, so the pixel's two bytes are looked
 * up apart and put together: one loop for every format. The tables are made
 * again when the format changes; caller holds the lock. raw may be the upper
 * half of out: a pixel is read before its result is written over it. */
static ULONG from16[2][256];
static UBYTE from16Fmt = 0xff;

static void row_from_16(UBYTE fmt, const UBYTE *raw, ULONG *out, WORD n)
{
    const ULONG *first = from16[0], *second = from16[1];
    ULONG *e = out + n;
    if (n <= 0)
        return;
    if (from16Fmt != fmt) {
        UWORD i;
        for (i = 0; i < 256; i++) {
            from16[0][i] = rgb32(fmt, i << 8);
            from16[1][i] = rgb32(fmt, i);
        }
        from16Fmt = fmt;
    }
    do {
        ULONG c = first[*raw++];
        c |= second[*raw++];
        *out++ = c;
    } while (out != e);
}

#endif
