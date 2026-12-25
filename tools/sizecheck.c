/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/* sizecheck.c - screens of different sizes open together: the mouse reaches the
 * corner of each one that comes to the front and no further, and none is left
 * moved sideways (PR #85).
 *
 *   sizecheck BIG=$7A000003 SMALL=$7A000001
 *
 * Moves the mouse itself, through input.device: hands off while it runs.
 * Prints a line per check and "sizecheck: N of M checks failed". */
#include <exec/types.h>
#include <exec/io.h>
#include <devices/input.h>
#include <devices/inputevent.h>
#include <graphics/displayinfo.h>
#include <graphics/view.h>
#include <intuition/intuition.h>
#include <intuition/intuitionbase.h>
#include <intuition/screens.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failed;
static struct IOStdReq *io;

static void check(BOOL ok, const char *what)
{
    checks++;
    if (!ok) failed++;
    printf("  %-58s %s\n", what, ok ? "ok" : "FAILED");
}

static WORD maxX, maxY;             /* how far the mouse got while the screen was in front */

static void push(WORD x, WORD y, struct Screen *s)
{
    static struct InputEvent ie;
    int i;

    for (i = 0; i < 12; i++) {
        memset(&ie, 0, sizeof(ie));
        ie.ie_Class = IECLASS_RAWMOUSE;
        ie.ie_Code = IECODE_NOBUTTON;
        ie.ie_Qualifier = IEQUALIFIER_RELATIVEMOUSE;
        ie.ie_X = x;
        ie.ie_Y = y;
        io->io_Command = IND_WRITEEVENT;
        io->io_Data = &ie;
        io->io_Length = sizeof(ie);
        DoIO((struct IORequest *)io);
        Forbid();
        if (s && IntuitionBase->FirstScreen == s) {
            if (s->MouseX > maxX) maxX = s->MouseX;
            if (s->MouseY > maxY) maxY = s->MouseY;
        }
        Permit();
        Delay(2);
    }
    Delay(10);
}

static void front(struct Screen *s)
{
    if (IntuitionBase->FirstScreen != s) {
        ScreenToFront(s);
        Delay(15);
    }
}

/* the screen in front: the mouse to the bottom right corner. With two boards
 * a push past the edge goes on to the other board's screen: what counts is how
 * far it got before that. */
static void corner(struct Screen *s, const char *what)
{
    struct ViewPortExtra *vpe = s->ViewPort.ColorMap->cm_vpe;
    char line[100];

    push(-400, -400, NULL);
    front(s);
    maxX = maxY = -1;
    push(0, 400, s);
    push(400, 0, s);
    front(s);
    printf("    %dx%d: mouse %d,%d  left %d top %d", s->Width, s->Height, maxX, maxY, s->LeftEdge, s->TopEdge);
    if (vpe)
        printf("  clip %d,%d-%d,%d", vpe->DisplayClip.MinX, vpe->DisplayClip.MinY, vpe->DisplayClip.MaxX, vpe->DisplayClip.MaxY);
    printf("\n");
    sprintf(line, "%s: the mouse reaches the corner", what);
    check(maxX == s->Width - 1 && maxY == s->Height - 1, line);
    sprintf(line, "%s: not scrolled", what);
    check(s->LeftEdge == 0 && s->TopEdge == 0, line);
}

static struct Screen *scr(ULONG id)
{
    struct DimensionInfo di;
    struct Screen *s;

    if (!GetDisplayInfoData(NULL, (UBYTE *)&di, sizeof(di), DTAG_DIMS, id))
        return NULL;
    s = OpenScreenTags(NULL, SA_DisplayID, id, SA_Depth, di.MaxDepth, SA_Width, di.Nominal.MaxX + 1,
                       SA_Height, di.Nominal.MaxY + 1, SA_Title, (ULONG)"sizecheck", SA_Type, CUSTOMSCREEN, TAG_DONE);
    Delay(15);
    return s;
}

static void sideways(struct Screen *s, const char *what)
{
    char line[100];
    MoveScreen(s, 60, 0);
    Delay(15);
    printf("    after MoveScreen(+60,0): left %d, DxOffset %d\n", s->LeftEdge, s->ViewPort.DxOffset);
    sprintf(line, "%s: stays at column 0", what);
    check(s->LeftEdge == 0 && s->ViewPort.DxOffset == 0, line);
}

int main(void)
{
    LONG args[2] = { 0, 0 };
    struct RDArgs *ra;
    struct MsgPort *port;
    struct Screen *big = NULL, *one = NULL, *two = NULL, *late = NULL;
    ULONG bid, sid;

    if (!(ra = ReadArgs("BIG/A,SMALL/A", args, NULL))) {
        PrintFault(IoErr(), "sizecheck");
        return 20;
    }
    bid = strtoul((char *)args[0] + (*(char *)args[0] == '$'), NULL, 16);
    sid = strtoul((char *)args[1] + (*(char *)args[1] == '$'), NULL, 16);
    FreeArgs(ra);
    port = CreateMsgPort();
    io = (struct IOStdReq *)CreateIORequest(port, sizeof(*io));
    if (!io || OpenDevice((STRPTR)"input.device", 0, (struct IORequest *)io, 0)) {
        puts("sizecheck: no input.device");
        return 20;
    }
    printf("sizecheck $%08lx $%08lx\n", (unsigned long)bid, (unsigned long)sid);
    if ((big = scr(bid)))
        corner(big, "large alone");
    if (big && (one = scr(sid))) {
        corner(one, "small over large");
        sideways(one, "small over large");
        ScreenToFront(big);                /* (before a second small one opens: Intuition allows */
        Delay(15);                         /* the difference to the front screen's DisplayClip) */
        sideways(one, "small behind large");
        ScreenToFront(one);
        Delay(15);
        corner(one, "small to front");
    }
    if (one && (two = scr(sid))) {
        corner(two, "second small");
        sideways(two, "small in front");
        ScreenToBack(two);
        ScreenToBack(one);
        Delay(15);
        ScreenToFront(big);
        Delay(15);
        corner(big, "large in front again");
        sideways(one, "small behind");
        ScreenToFront(one);
        Delay(15);
        corner(one, "small in front again");
        if ((late = scr(bid)))
            corner(late, "large opened over small");
    }
    check(big && one && two && late, "the screens opened");
    push(-400, -400, NULL);
    if (late) CloseScreen(late);
    if (two) CloseScreen(two);
    if (one) CloseScreen(one);
    if (big) CloseScreen(big);
    CloseDevice((struct IORequest *)io);
    DeleteIORequest((struct IORequest *)io);
    DeleteMsgPort(port);
    printf("sizecheck: %d of %d checks failed\n", failed, checks);
    return failed ? 5 : 0;
}
