/* syscheck.c - what PrismD gives Intuition and graphics.library, on one mode:
 * the CyberGraphX semaphore, the size limits of the display database and a
 * screen as large as they say, colour 0 around DisplayBeep(), WaitBOVP().
 *
 *   syscheck MODEID=$7A000101
 *
 * Prints a line per check and "syscheck: N of M checks failed". */
#include <exec/types.h>
#include <exec/semaphores.h>
#include <graphics/displayinfo.h>
#include <graphics/gfxmacros.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <dos/dos.h>
#include <dos/rdargs.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/cybergraphics.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Library *CyberGfxBase;
static int checks, failed;

static void check(BOOL ok, const char *what)
{
    checks++;
    if (!ok) failed++;
    printf("  %-52s %s\n", what, ok ? "ok" : "FAILED");
}

static ULONG ms(void)
{
    struct DateStamp d;
    DateStamp(&d);
    return d.ds_Minute * 60000UL + d.ds_Tick * 20UL;
}

static void set0(struct Screen *s, ULONG rgb)
{
    SetRGB32(&s->ViewPort, 0, (rgb >> 16) * 0x01010101UL, ((rgb >> 8) & 255) * 0x01010101UL,
             (rgb & 255) * 0x01010101UL);
}

/* fill a patch with pen 0, read its colour back */
static ULONG patch0(struct Screen *s, WORD n)
{
    SetAPen(&s->RastPort, 0);
    RectFill(&s->RastPort, 20 + n * 20, 100, 35 + n * 20, 115);
    WaitBlit();
    return ReadRGBPixel(&s->RastPort, 25 + n * 20, 105) & 0xffffff;
}

static struct Screen *scr(ULONG id, ULONG depth, ULONG w, ULONG h, BOOL scroll)
{
    return OpenScreenTags(NULL, SA_DisplayID, id, SA_Depth, depth, SA_Width, w, SA_Height, h,
                          SA_AutoScroll, scroll, SA_Quiet, TRUE, SA_Type, CUSTOMSCREEN, TAG_DONE);
}

int main(void)
{
    LONG args[1] = { 0 };
    struct RDArgs *ra;
    struct DimensionInfo di;
    struct Screen *s;
    ULONG id, w, h, depth, a, b, t;
    ULONG c[3];
    LONG i;
    char line[80];

    if (!(ra = ReadArgs("MODEID/A", args, NULL))) {
        PrintFault(IoErr(), "syscheck");
        return 20;
    }
    id = strtoul((char *)args[0] + (*(char *)args[0] == '$'), NULL, 16);
    FreeArgs(ra);
    if (!(CyberGfxBase = OpenLibrary("cybergraphics.library", 41)) ||
        !GetDisplayInfoData(NULL, (UBYTE *)&di, sizeof(di), DTAG_DIMS, id)) {
        puts("syscheck: no cybergraphics.library or no such mode");
        CloseLibrary(CyberGfxBase);
        return 20;
    }
    printf("syscheck $%08lx\n", (unsigned long)id);
    w = di.Nominal.MaxX + 1;
    h = di.Nominal.MaxY + 1;
    depth = di.MaxDepth;

    Forbid();
    a = (ULONG)FindSemaphore((STRPTR)"cybergraphics.library");
    Permit();
    check(a != 0, "semaphore cybergraphics.library");

    printf("  mode %lux%lu, screens up to %ux%u\n", (unsigned long)w, (unsigned long)h, di.MaxRasterWidth, di.MaxRasterHeight);
    check(di.MaxRasterWidth >= w && di.MaxRasterHeight >= h, "limits at least the mode's size");
    if (di.MaxRasterWidth > w) {
        if ((s = scr(id, depth, di.MaxRasterWidth, di.MaxRasterHeight, TRUE))) {
            ULONG bw = GetBitMapAttr(s->RastPort.BitMap, BMA_WIDTH), bh = GetBitMapAttr(s->RastPort.BitMap, BMA_HEIGHT);
            check(s->Width == di.MaxRasterWidth && s->Height == di.MaxRasterHeight && bw >= s->Width && bh >= s->Height,
                  "a screen of the largest size");
            SetAPen(&s->RastPort, 1);
            RectFill(&s->RastPort, s->Width - 8, s->Height - 8, s->Width - 1, s->Height - 1);
            check(ReadPixel(&s->RastPort, s->Width - 1, s->Height - 1) == 1, "its last pixel");
            CloseScreen(s);
        } else
            check(FALSE, "a screen of the largest size");
    }

    if (!(s = scr(id, depth, w, h, FALSE))) {
        check(FALSE, "a screen of the mode's size");
        goto out;
    }
    check(s->Width == w && s->Height == h, "a screen of the mode's size");
    set0(s, 0xaaaaaa);
    Delay(10);
    a = patch0(s, 0);
    DisplayBeep(s);
    b = patch0(s, 1);
    if (depth > 8) {
        sprintf(line, "pen 0 during a beep %06lx, before %06lx", (unsigned long)b, (unsigned long)a);
        check(a == b, line);
        /* a colour set while it beeps: Intuition puts its own back or not,
         * the pixels must have what the ColorMap has when the beep is over */
        DisplayBeep(NULL);
        set0(s, 0x336699);
        Delay(50);
        b = patch0(s, 2);
        GetRGB32(s->ViewPort.ColorMap, 0, 1, c);
        set0(s, ((c[0] >> 8) & 0xff0000) | ((c[1] >> 16) & 0xff00) | (c[2] >> 24));
        Delay(5);
        a = patch0(s, 3);
        sprintf(line, "pen 0 set during a beep %06lx, wanted %06lx", (unsigned long)b, (unsigned long)a);
        check(a == b && a != 0, line);
        for (i = 0; i < 3; i++) { DisplayBeep(s); Delay(3); }
        Delay(50);
        b = patch0(s, 4);
        sprintf(line, "pen 0 after three beeps %06lx", (unsigned long)b);
        check(a == b, line);
    } else {
        Delay(50);
        b = patch0(s, 2);
        check(a == b, "pen 0 after a beep");
    }

    /* 50 waits: at once where the board's driver has no free wait, a second
     * or so where it has; never stuck */
    t = ms();
    for (i = 0; i < 50; i++) WaitBOVP(&s->ViewPort);
    t = ms() - t;
    printf("  50 WaitBOVP: %lu ms\n", (unsigned long)t);
    check(t < 3000, "WaitBOVP comes back");
    CloseScreen(s);
out:
    CloseLibrary(CyberGfxBase);
    printf("syscheck: %d of %d checks failed\n", failed, checks);
    return failed ? 5 : 0;
}
