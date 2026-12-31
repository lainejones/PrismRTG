/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * bigpointer - a 64x64 pointer on a window, for a test of pointers larger
 * than a board's sprite.
 *
 *   bigpointer [SECS=10] [SIZE=64] [PEN=1] [XOFF=0] [YOFF=0] [LORES|HIRES|OLD] [SIZEGAD]
 *
 * Opens a window on the Workbench and gives it a solid square pointer of
 * SIZE pixels (two planes, pen 1 = the screen's sprite colour 17) through
 * pointerclass (V39), then holds it for SECS seconds. A board whose sprite
 * is smaller than SIZE must show it through PrismRTG's software pointer.
 * XOFF, YOFF: where the square is from the hot spot (0 or less). LORES,
 * HIRES: the resolution it asks for, as Pointer preferences do; the
 * screen's own without. OLD: the pointer is set with SetPointer, as programs
 * from before OS 3.0 do (16 pixels wide, SIZE rows, in chip RAM). SIZEGAD:
 * the window has a size gadget, over which Intuition (3.2) shows its own
 * pointer in place of the window's.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <intuition/pointerclass.h>
#include <graphics/gfx.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <stdio.h>

struct IntuitionBase *IntuitionBase;
struct GfxBase *GfxBase;

int main(void)
{
    static const char *template = "SECS/K/N,SIZE/K/N,PEN/K/N,XOFF/K,YOFF/K,LORES/S,HIRES/S,OLD/S,SIZEGAD/S";
    LONG args[9] = { 0 }, xoff = 0, yoff = 0;
    struct RDArgs *rda;
    struct Window *win = NULL;
    struct BitMap *bm = NULL;
    APTR ptr = NULL;
    UWORD *old = NULL;
    ULONG secs = 10, size = 64, pen = 1, x, y;
    int rc = 20;

    if (!(rda = ReadArgs((STRPTR)template, args, NULL))) {
        PrintFault(IoErr(), (STRPTR)"bigpointer");
        return 20;
    }
    if (args[0]) secs = *(LONG *)args[0];
    if (args[1]) size = *(LONG *)args[1];
    if (args[2]) pen = *(LONG *)args[2];
    if (args[3]) StrToLong((STRPTR)args[3], &xoff);
    if (args[4]) StrToLong((STRPTR)args[4], &yoff);
    if (pen < 1 || pen > 3) pen = 1;
    if (size < 16) size = 16;
    if (size > 64) size = 64;
    IntuitionBase = (struct IntuitionBase *)OpenLibrary((STRPTR)"intuition.library", 39);
    GfxBase = (struct GfxBase *)OpenLibrary((STRPTR)"graphics.library", 39);
    if (!IntuitionBase || !GfxBase) goto out;
    /* a solid square in pen 1, with a one-pixel pen-2 frame so its edge
     * can be seen against anything */
    if (!(bm = AllocBitMap(size, size, 2, BMF_CLEAR, NULL))) goto out;
    for (y = 0; y < size; y++)
        for (x = 0; x < size; x++) {
            BOOL edge = x == 0 || y == 0 || x == size - 1 || y == size - 1;
            UBYTE *p0 = bm->Planes[0] + y * bm->BytesPerRow + (x >> 3);
            UBYTE *p1 = bm->Planes[1] + y * bm->BytesPerRow + (x >> 3);
            if (edge) *p1 |= 0x80 >> (x & 7);
            else {
                if (pen & 1) *p0 |= 0x80 >> (x & 7);
                if (pen & 2) *p1 |= 0x80 >> (x & 7);
            }
        }
    win = OpenWindowTags(NULL, WA_Left, 100, WA_Top, 100, WA_Width, 400, WA_Height, 300,
                         WA_Title, (ULONG)"bigpointer", WA_Flags, WFLG_DRAGBAR | WFLG_ACTIVATE | (args[8] ? WFLG_SIZEGADGET : 0),
                         WA_MinWidth, 100, WA_MinHeight, 60, WA_MaxWidth, ~0UL, WA_MaxHeight, ~0UL,
                         WA_IDCMP, IDCMP_CLOSEWINDOW, TAG_DONE);
    if (!win) { printf("bigpointer: no window\n"); goto out; }
    if (args[7]) {
        /* sprite data: two control words, a word of each plane a row, two zero words */
        UWORD rows = size;
        if (!(old = AllocMem((rows + 2) * 4, MEMF_CHIP | MEMF_CLEAR))) goto out;
        for (y = 0; y < rows; y++) {
            BOOL edge = y == 0 || y == rows - 1;
            old[2 + y * 2] = edge ? 0 : (pen & 1) ? 0x7ffe : 0;
            old[3 + y * 2] = edge ? 0xffff : (pen & 2) ? 0xffff : 0x8001;
        }
        SetPointer(win, old, rows, 16, xoff, yoff);
        printf("bigpointer: 16x%u SetPointer pointer for %lu s\n", rows, (unsigned long)secs);
        fflush(stdout);
        Delay(secs * 50);
        ClearPointer(win);
        rc = 0;
        goto out;
    }
    ptr = NewObject(NULL, (STRPTR)"pointerclass", POINTERA_BitMap, (ULONG)bm, POINTERA_WordWidth, (size + 15) / 16,
                    POINTERA_XOffset, xoff, POINTERA_YOffset, yoff,
                    POINTERA_XResolution, args[5] ? POINTERXRESN_140NS : args[6] ? POINTERXRESN_70NS : POINTERXRESN_SCREENRES,
                    POINTERA_YResolution, args[5] ? POINTERYRESN_HIGH : POINTERYRESN_SCREENRES,
                    TAG_DONE);
    if (!ptr) { printf("bigpointer: no pointer object\n"); goto out; }
    SetWindowPointer(win, WA_Pointer, (ULONG)ptr, TAG_DONE);
    printf("bigpointer: %lux%lu pointer set for %lu s\n", (unsigned long)size, (unsigned long)size, (unsigned long)secs);
    fflush(stdout);
    Delay(secs * 50);
    SetWindowPointer(win, WA_Pointer, 0, TAG_DONE);
    rc = 0;
out:
    if (ptr) DisposeObject(ptr);
    if (win) CloseWindow(win);
    if (bm) FreeBitMap(bm);
    if (old) FreeMem(old, (size + 2) * 4);
    if (GfxBase) CloseLibrary((struct Library *)GfxBase);
    if (IntuitionBase) CloseLibrary((struct Library *)IntuitionBase);
    FreeArgs(rda);
    return rc;
}
