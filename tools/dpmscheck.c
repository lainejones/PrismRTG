/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/* dpmscheck.c - a program's monitor sleep (PR #83), one call at a time:
 *
 *   dpmscheck LEVEL=3 [BOARD=1]
 *
 * CVideoCtrlTagList(SETVC_DPMSLevel) with 0 on, 1 standby, 2 suspend, 3 off on
 * the ViewPort of the first screen that board shows. The pictures are looked at
 * from outside (winuae-src's prism-tools/dpmscheck.py). */
#include <exec/types.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <intuition/intuitionbase.h>
#include <intuition/screens.h>
#include <cybergraphx/cybergraphics.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/cybergraphics.h>
#include <stdio.h>

struct Library *CyberGfxBase;

int main(void)
{
    LONG *args[2] = { NULL, NULL };
    struct RDArgs *ra;
    struct Screen *s;
    ULONG level, board, id = 0;

    if (!(ra = ReadArgs("LEVEL/N/A,BOARD/N", (LONG *)args, NULL))) {
        PrintFault(IoErr(), "dpmscheck");
        return 20;
    }
    level = *args[0];
    board = args[1] ? *args[1] : 0;
    FreeArgs(ra);
    if (!(CyberGfxBase = OpenLibrary("cybergraphics.library", 41))) {
        puts("dpmscheck: no cybergraphics.library");
        return 20;
    }
    Forbid();
    for (s = IntuitionBase->FirstScreen; s; s = s->NextScreen) {
        id = GetVPModeID(&s->ViewPort);
        if ((id & 0xffff0000UL) == (0x7a000000UL | board << 16))
            break;
    }
    Permit();
    if (s)
        CVideoCtrlTags(&s->ViewPort, SETVC_DPMSLevel, level, TAG_DONE);
    printf("dpmscheck: level %lu on %s $%08lx\n", (unsigned long)level, s ? "mode" : "no screen", (unsigned long)id);
    CloseLibrary(CyberGfxBase);
    return s ? 0 : 5;
}
