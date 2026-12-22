/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/* alphabench: times cybergraphics.library's blending calls
 * (WritePixelArrayAlpha, BltTemplateAlpha, ProcessPixelArray's tint and
 * gradient) at 8, 16 and 32 bits, half a second each, and prints a checksum of
 * what each drew once on a fixed background, to compare two builds. */
#include <exec/types.h>
#include <exec/memory.h>
#include <devices/timer.h>
#include <graphics/gfx.h>
#include <intuition/intuition.h>
#include <cybergraphx/cybergraphics.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/timer.h>
#include <proto/cybergraphics.h>
#include <stdio.h>

#ifndef RECTFMT_RAW
#define RECTFMT_RAW 5
#endif

struct Library *CyberGfxBase;
struct Device *TimerBase;
static struct timerequest tr;
static struct RastPort *rp;

#define RA(t, n, r, v) register t n __asm(r) = (v)

static ULONG WPAAlpha(APTR src, UWORD sx, UWORD sy, UWORD smod, struct RastPort *rp,
                      UWORD dx, UWORD dy, UWORD w, UWORD h, ULONG ga)
{
    RA(APTR, a0, "a0", src); RA(ULONG, d0, "d0", sx); RA(ULONG, d1, "d1", sy); RA(ULONG, d2, "d2", smod);
    RA(struct RastPort *, a1, "a1", rp); RA(ULONG, d3, "d3", dx); RA(ULONG, d4, "d4", dy);
    RA(ULONG, d5, "d5", w); RA(ULONG, d6, "d6", h); RA(ULONG, d7, "d7", ga);
    RA(struct Library *, a6, "a6", CyberGfxBase);
    __asm volatile ("jsr -216(%%a6)" : "+r"(d0), "+r"(d1), "+r"(a0), "+r"(a1)
                    : "r"(d2), "r"(d3), "r"(d4), "r"(d5), "r"(d6), "r"(d7), "r"(a6) : "cc", "memory");
    return d0;
}

static void BTAlpha(APTR src, LONG sx, LONG smod, struct RastPort *rp, LONG dx, LONG dy, LONG w, LONG h)
{
    RA(APTR, a0, "a0", src); RA(LONG, d0, "d0", sx); RA(LONG, d1, "d1", smod);
    RA(struct RastPort *, a1, "a1", rp); RA(LONG, d2, "d2", dx); RA(LONG, d3, "d3", dy);
    RA(LONG, d4, "d4", w); RA(LONG, d5, "d5", h); RA(struct Library *, a6, "a6", CyberGfxBase);
    __asm volatile ("jsr -222(%%a6)" : "+r"(d0), "+r"(d1), "+r"(a0), "+r"(a1)
                    : "r"(d2), "r"(d3), "r"(d4), "r"(d5), "r"(a6) : "cc", "memory");
}

static ULONG PPArray(struct RastPort *rp, ULONG x, ULONG y, ULONG w, ULONG h, ULONG op, LONG v,
                     struct TagItem *tags)
{
    RA(struct RastPort *, a1, "a1", rp); RA(ULONG, d0, "d0", x); RA(ULONG, d1, "d1", y);
    RA(ULONG, d2, "d2", w); RA(ULONG, d3, "d3", h); RA(ULONG, d4, "d4", op); RA(LONG, d5, "d5", v);
    RA(struct TagItem *, a2, "a2", tags); RA(struct Library *, a6, "a6", CyberGfxBase);
    __asm volatile ("jsr -228(%%a6)" : "+r"(d0), "+r"(d1), "+r"(a1)
                    : "r"(d2), "r"(d3), "r"(d4), "r"(d5), "r"(a2), "r"(a6) : "a0", "cc", "memory");
    return d0;
}

#define W 128
#define H 64
static ULONG argb[W * H];                /* every alpha, darker and lighter than what is under it */
static UBYTE tmpl[W * H], buf[W * H * 4], back[W * H * 3];

static void t_wpa(void)  { WPAAlpha(argb, 0, 0, W * 4, rp, 0, 0, W, H, 0xffffffff); }
static void t_wpag(void) { WPAAlpha(argb, 0, 0, W * 4, rp, 0, 0, W, H, 0x90000000); }
static void t_bta(void)  { BTAlpha(tmpl, 0, W, rp, 0, 0, W, H); }
static void t_tint(void) { PPArray(rp, 0, 0, W, H, 3, 0x60a040c0, NULL); }
static void t_blur(void) { PPArray(rp, 0, 0, W, H, 4, 200, NULL); }
static const struct { const char *name; void (*fn)(void); } T[] = {
    { "WritePixelArrayAlpha", t_wpa }, { "  with global alpha", t_wpag },
    { "BltTemplateAlpha", t_bta }, { "ProcessPixelArray tint", t_tint },
    { "ProcessPixelArray blur", t_blur }
};
#define NT (sizeof(T) / sizeof(T[0]))
static ULONG sum[NT];

static void depth(LONG d)
{
    struct EClockVal ev;
    ULONG id = BestCModeIDTags(CYBRBIDTG_Depth, d, CYBRBIDTG_NominalWidth, 640,
                               CYBRBIDTG_NominalHeight, 480, TAG_DONE), i, k, raw;
    struct Screen *s = id == INVALID_ID ? NULL :
        OpenScreenTags(NULL, SA_DisplayID, id, SA_Depth, d, SA_Width, 640, SA_Height, 480,
                       SA_Quiet, TRUE, SA_ShowTitle, FALSE, TAG_DONE);
    if (!s) {
        printf("alphabench: no %ld-bit screen\n", (long)d);
        return;
    }
    rp = &s->RastPort;
    raw = W * GetCyberMapAttr(rp->BitMap, CYBRMATTR_BPPIX);
    printf("alphabench: mode $%08lx, %ld bits\n", (unsigned long)id, (long)d);
    SetRGB32(&s->ViewPort, 1, 0x20000000, 0xc0000000, 0x60000000);
    SetAPen(rp, 1);
    /* every checksum before any timing: at 8 bits the pens remembered for the
     * colours drawn so far decide, and a timed loop's rounds depend on the speed */
    for (k = 0; k < NT; k++) {
        ULONG h = 2166136261UL;
        WritePixelArray(back, 0, 0, W * 3, rp, 0, 0, W, H, RECTFMT_RGB);
        T[k].fn();
        ReadPixelArray(buf, 0, 0, raw, rp, 0, 0, W, H, RECTFMT_RAW);
        for (i = 0; i < raw * H; i++)
            h = (h ^ buf[i]) * 16777619UL;
        sum[k] = h;
    }
    for (k = 0; k < NT; k++) {
        ULONG f, t0, el, n = 0;
        f = ReadEClock(&ev);
        t0 = ev.ev_lo;
        do {
            T[k].fn();
            n++;
            ReadEClock(&ev);
            el = ev.ev_lo - t0;
        } while (el < f / 2);
        printf("  %-24s %08lx %8lu Kpix/s\n", T[k].name, (unsigned long)sum[k],
               (unsigned long)((double)n * W * H * f / el / 1000));
    }
    CloseScreen(s);
}

int main(void)
{
    struct MsgPort *mp;
    ULONG i, x = 1;
    if (!(CyberGfxBase = OpenLibrary("cybergraphics.library", 41)))
        return 20;
    for (i = 0; i < W * H; i++) {
        x = x * 1103515245UL + 12345;
        argb[i] = (i & 255) << 24 | x >> 8;
        tmpl[i] = i;
        back[i * 3] = i >> 4; back[i * 3 + 1] = x >> 12; back[i * 3 + 2] = i * 3;
    }
    if ((mp = CreateMsgPort())) {
        tr.tr_node.io_Message.mn_ReplyPort = mp;
        if (!OpenDevice(TIMERNAME, UNIT_ECLOCK, (struct IORequest *)&tr, 0)) {
            TimerBase = tr.tr_node.io_Device;
            depth(8); depth(16); depth(32);
            CloseDevice((struct IORequest *)&tr);
        }
        DeleteMsgPort(mp);
    }
    CloseLibrary(CyberGfxBase);
    return 0;
}
