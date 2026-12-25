/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/* row_from_16 gives rgb32's colour for every pixel value in every format, in
 * place as cgx.c calls it. row_to_16 gives rgb16's pixel for every value of every channel, in every
 * 15/16-bit format, from every source layout, at odd and even addresses, and
 * writes exactly n pixels. */
#include <exec/types.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "prismint.h"
#include "row16.h"

static UBYTE src[600 * 4 + 8];
static UWORD out[604];
static ULONG tab[256], wide[4096];

int main(void)
{
    static const UBYTE fmts[] = { PF_RGB565BE, PF_RGB565LE, PF_BGR565LE, PF_RGB555BE, PF_RGB555LE, PF_BGR555LE };
    static const struct { UBYTE sb, ro, go, bo, lut; } lay[] = {
        { 3, 0, 1, 2, 0 }, { 4, 0, 1, 2, 0 }, { 4, 1, 2, 3, 0 }, { 1, 0, 0, 0, 0 }, { 1, 0, 0, 0, 1 }
    };
    static const WORD lens[] = { 0, 1, 2, 3, 7, 256, 600 };
    ULONG x = 1, f, l, o, k, i;
    for (i = 0; i < 256; i++)                   /* rubbish in the unused byte */
        tab[i] = (0xa5UL << 24) | (i << 16) | ((i * 7 & 255) << 8) | (255 - i);
    /* the bytes 0-255 pass through each channel, the others changing with them */
    for (i = 0; i < sizeof(src); i++) {
        x = x * 1103515245UL + 12345;
        src[i] = i < 1024 ? (i / 4 + (i & 3) * 85) : x >> 16;
    }
    for (f = 0; f < 6; f++)
        for (l = 0; l < 5; l++)
            for (o = 0; o < 4; o++)
                for (k = 0; k < sizeof(lens) / sizeof(lens[0]); k++) {
                    WORD n = lens[k];
                    const UBYTE *s = src + o;
                    memset(out, 0x5a, sizeof(out));
                    row_to_16(fmts[f], s, lay[l].sb, lay[l].ro, lay[l].go, lay[l].bo,
                              lay[l].lut ? tab : NULL, out + 1, n);
                    assert(out[0] == 0x5a5a && out[n + 1] == 0x5a5a);
                    for (i = 0; i < n; i++, s += lay[l].sb) {
                        ULONG c = tab[s[0]];
                        UWORD want = lay[l].lut ? rgb16(fmts[f], c >> 16, c >> 8, c)
                                   : rgb16(fmts[f], s[lay[l].ro], s[lay[l].go], s[lay[l].bo]);
                        if (out[i + 1] != want) {
                            printf("format %u layout %lu offset %lu pixel %lu: %04x, not %04x\n", fmts[f],
                                   (unsigned long)l, (unsigned long)o, (unsigned long)i, out[i + 1], want);
                            return 10;
                        }
                    }
                }
    for (f = 0; f < 2; f++)                     /* blue first, big-endian */
        for (l = 0; l < 3; l++)                 /* BGR, BGRA, ABGR */
            for (o = 0; o < 4; o++) {
                UBYTE sb = l ? 4 : 3, bo = l == 2, be = f ? PF_RGB555BE : PF_RGB565BE;
                const UBYTE *s = src + o;
                memset(out, 0x5a, sizeof(out));
                row_to_16(f ? R16_555BE_BLUE : R16_565BE_BLUE, s, sb, bo, bo + 1, bo + 2, NULL, out + 1, 600);
                assert(out[0] == 0x5a5a && out[601] == 0x5a5a);
                for (i = 0; i < 600; i++, s += sb)
                    if (out[i + 1] != rgb16(be, s[bo + 2], s[bo + 1], s[bo])) {
                        printf("blue first %lu layout %lu offset %lu pixel %lu: %04x\n", (unsigned long)f,
                               (unsigned long)l, (unsigned long)o, (unsigned long)i, out[i + 1]);
                        return 10;
                    }
            }
    for (k = 0; k < 2; k++)                     /* twice: the tables follow the format */
        for (f = 0; f < 6; f++)
            for (x = 0; x < 65536; x += 4096) {
                UWORD *raw = (UWORD *)wide + 4096;
                for (i = 0; i < 4096; i++)
                    raw[i] = x + i;
                row_from_16(fmts[f], (UBYTE *)raw, wide, 4096);
                for (i = 0; i < 4096; i++)
                    if (wide[i] != rgb32(fmts[f], x + i)) {
                        printf("format %u pixel %04lx: %06lx, not %06lx\n", fmts[f], (unsigned long)(x + i),
                               (unsigned long)wide[i], (unsigned long)rgb32(fmts[f], x + i));
                        return 10;
                    }
            }
    puts("rows to and from 15/16-bit pixels passed");
    return 0;
}
