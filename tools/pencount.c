/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/* pencount - the Workbench screen's pens (issue #81): how many are free,
 * shared and exclusive, and how many a program can still get for itself.
 * Works on any system: compare a PRISM, a P96 and a native Workbench.
 *   pencount [PENS] [MODES]   (PENS: each shared pen, its users and colour;
 *                              MODES: the RTG modes of the display database) */
#include <exec/types.h>
#include <graphics/displayinfo.h>
#include <graphics/view.h>
#include <intuition/intuitionbase.h>
#include <intuition/screens.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    static WORD got[256];
    struct Screen *s;
    struct ColorMap *cm;
    struct PaletteExtra *pe;
    ULONG id, i, n = 0, users = 0, used = 0;
    LONG p;

    if (argc > 1 && !stricmp(argv[argc - 1], "MODES")) {
        struct DimensionInfo d;
        struct NameInfo ni;
        for (id = INVALID_ID; (id = NextDisplayInfo(id)) != INVALID_ID; )
            if (GetDisplayInfoData(NULL, (UBYTE *)&d, sizeof(d), DTAG_DIMS, id) && d.MaxDepth >= 8 &&
                GetDisplayInfoData(NULL, (UBYTE *)&ni, sizeof(ni), DTAG_NAME, id))
                printf("mode $%08lx %dx%dx%d %s\n", (unsigned long)id, d.Nominal.MaxX + 1, d.Nominal.MaxY + 1, d.MaxDepth, ni.Name);
    }
    if (!(s = LockPubScreen((STRPTR)"Workbench"))) {
        puts("pencount: no Workbench screen");
        return 20;
    }
    cm = s->ViewPort.ColorMap;
    id = GetVPModeID(&s->ViewPort);
    printf("Workbench mode $%08lx %dx%d depth %d (bitmap %lu, flags %lx), colour map of %u\n", (unsigned long)id,
           s->Width, s->Height, s->RastPort.BitMap->Depth, (unsigned long)GetBitMapAttr(s->RastPort.BitMap, BMA_DEPTH),
           (unsigned long)GetBitMapAttr(s->RastPort.BitMap, BMA_FLAGS), cm->Count);
    if ((pe = cm->PalExtra)) {
        ObtainSemaphore(&pe->pe_Semaphore);
        printf("sharable %u, first free %u, free %u, first shared %u, shared %u\n", pe->pe_SharableColors,
               pe->pe_FirstFree, pe->pe_NFree, pe->pe_FirstShared, pe->pe_NShared);
        for (i = 0; i <= pe->pe_SharableColors && i < 256; i++) {
            ULONG c[3];
            UWORD r = pe->pe_RefCnt ? pe->pe_RefCnt[i] : 0;
            if (r) used++, users += r;
            if (r && argc > 1 && !stricmp(argv[1], "PENS")) {
                GetRGB32(cm, i, 1, c);
                printf("  pen %3lu users %4u colour %02lx%02lx%02lx\n", (unsigned long)i, r,
                       (unsigned long)(c[0] >> 24), (unsigned long)(c[1] >> 24), (unsigned long)(c[2] >> 24));
            }
        }
        ReleaseSemaphore(&pe->pe_Semaphore);
    } else
        puts("no PalExtra");
    while (n < 256 && (p = ObtainPen(cm, -1, 0, 0, 0, PENF_EXCLUSIVE | PENF_NO_SETCOLOR)) >= 0)
        got[n++] = p;
    for (i = 0; i < n; i++)
        ReleasePen(cm, got[i]);
    printf("pencount: %lu pens to be had, %lu in use by %lu\n", (unsigned long)n, (unsigned long)used, (unsigned long)users);
    UnlockPubScreen(NULL, s);
    return 0;
}
