/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/* nosprite.c - a screen that asks for no pointer (P96SA_NoSprite) next to one
 * that has it. The screens are empty, so any pixel that differs in a picture
 * of the display is the pointer.
 *
 *   nosprite [WIDTH=640] [HEIGHT=480] [DEPTH=8]     (Run it: it stays)
 *   nosprite NEXT          the next step, printed once it is on the display
 *
 * Steps: 1 normal, 2 none (just opened), 3 normal to front, 4 none to front,
 * 5 none with new colours and a window with its own pointer, 6 none closed
 * (the normal one is in front again), 7 all closed. */
#include <exec/types.h>
#include <exec/ports.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <intuition/intuition.h>
#include <intuition/intuitionbase.h>
#include <intuition/screens.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <stdio.h>
#include "../src/p96api.h"

#define NAME "nosprite.port"

static struct Library *P96Base;
static struct { struct MsgPort port; volatile LONG step; char name[16]; } us = { .name = NAME };

static struct Screen *p96open(struct TagItem *tags)
{
    register struct TagItem *a0 __asm("a0") = tags;
    register struct Library *a6 __asm("a6") = P96Base;
    register struct Screen *d0 __asm("d0");
    __asm volatile ("jsr -90(%%a6)" : "=r"(d0), "+r"(a0) : "r"(a6) : "d1", "a1", "cc", "memory");
    return d0;
}

static LONG w = 640, h = 480, depth = 8;

static struct Screen *scr(BOOL none)
{
    struct TagItem t[] = {
        { P96SA_Width, w }, { P96SA_Height, h }, { P96SA_Depth, depth }, { P96SA_ShowTitle, FALSE },
        { P96SA_Quiet, TRUE }, { P96SA_Type, CUSTOMSCREEN }, { P96SA_NoSprite, none }, { TAG_DONE, 0 }
    };
    return p96open(t);
}

int main(void)
{
    static UWORD ptr[2 * 18];
    LONG args[4] = { 0 };
    struct RDArgs *ra;
    struct Screen *normal = NULL, *none = NULL;
    struct Window *win = NULL;
    int i, rc = 0;

    if (!(ra = ReadArgs((STRPTR)"WIDTH/K/N,HEIGHT/K/N,DEPTH/K/N,NEXT/S", args, NULL))) {
        PrintFault(IoErr(), (STRPTR)"nosprite");
        return 20;
    }
    if (args[0]) w = *(LONG *)args[0];
    if (args[1]) h = *(LONG *)args[1];
    if (args[2]) depth = *(LONG *)args[2];
    if (args[3]) {
        struct MsgPort *p;
        LONG was = 0, now = 0;
        FreeArgs(ra);
        Forbid();
        if ((p = FindPort((STRPTR)NAME))) {
            was = ((volatile LONG *)(p + 1))[0];
            Signal(p->mp_SigTask, SIGBREAKF_CTRL_F);
        }
        Permit();
        for (i = 0; p && i < 500 && now <= was; i++) {
            Delay(2);
            Forbid();
            now = (p = FindPort((STRPTR)NAME)) ? ((volatile LONG *)(p + 1))[0] : 7;
            Permit();
        }
        printf("nosprite: step %ld\n", (long)now);
        return p || now == 7 ? 0 : 10;
    }
    FreeArgs(ra);
    if (!(P96Base = OpenLibrary((STRPTR)"Picasso96API.library", 2)))
        return 20;
    us.port.mp_Node.ln_Name = us.name;
    us.port.mp_Node.ln_Type = NT_MSGPORT;
    us.port.mp_Flags = PA_IGNORE;
    us.port.mp_SigTask = FindTask(NULL);
    us.port.mp_MsgList.lh_Head = (struct Node *)&us.port.mp_MsgList.lh_Tail;
    us.port.mp_MsgList.lh_TailPred = (struct Node *)&us.port.mp_MsgList.lh_Head;
    us.port.mp_MsgList.lh_Type = NT_MESSAGE;
    AddPort(&us.port);
    for (i = 1; i <= 6; i++) {
        if (Wait(SIGBREAKF_CTRL_F | SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C)
            break;
        switch (i) {
        case 1: normal = scr(FALSE); break;
        case 2: none = scr(TRUE); break;
        case 3: if (normal) ScreenToFront(normal); break;
        case 4: if (none) ScreenToFront(none); break;
        case 5:
            if (none) {
                ULONG c;
                for (c = 17; c < 20; c++)
                    SetRGB32(&none->ViewPort, c, 0xffffffff, 0x80808080, 0);
                win = OpenWindowTags(NULL, WA_CustomScreen, (ULONG)none, WA_Left, 0, WA_Top, 0,
                                     WA_Width, w, WA_Height, h, WA_Borderless, TRUE, WA_Backdrop, TRUE,
                                     WA_Activate, TRUE, TAG_DONE);
                for (c = 2; c < 34; c++)
                    ptr[c] = 0xffff;
                if (win)
                    SetPointer(win, ptr, 16, 16, 0, 0);
            }
            break;
        case 6:
            if (win) { ClearPointer(win); CloseWindow(win); }
            if (none) CloseScreen(none);
            win = NULL;
            none = NULL;
            break;
        }
        if (!normal || (i >= 2 && i < 6 && !none) || (i == 5 && !win)) {
            printf("nosprite: a screen or window did not open at step %d\n", i);
            rc = 20;
            break;
        }
        Delay(25);
        us.step = i;
    }
    if (!rc && i > 6)
        Wait(SIGBREAKF_CTRL_F | SIGBREAKF_CTRL_C);
    if (win) { ClearPointer(win); CloseWindow(win); }
    if (none) CloseScreen(none);
    if (normal) CloseScreen(normal);
    RemPort(&us.port);
    CloseLibrary(P96Base);
    return rc;
}
