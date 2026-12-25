/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones
 * Copyright (C) 2026 Stefan Reinauer */
/*
 * p96.c - Prism's own "Picasso96API.library".
 *
 * Programs written for the Picasso96 API open a library of that name; a
 * few (PerfectPaint) only look for the file in LIBS:. Prism provides both:
 * PrismD adds this library to the system in memory, as it does for
 * cybergraphics.library, and the package carries a small library file
 * (tools/p96stub.S) that refuses to open when PrismD isn't running.
 *
 * Everything is implemented on Prism's own bitmaps, modes and clipper.
 * Memory-window PIPs are composed into private scanout storage.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <exec/libraries.h>
#include <exec/execbase.h>
#include <graphics/gfx.h>
#include <graphics/rastport.h>
#include <graphics/layers.h>
#include <graphics/modeid.h>
#include <intuition/intuition.h>
#include <intuition/screens.h>
#include <libraries/asl.h>
#include <utility/tagitem.h>
#include <utility/hooks.h>
#include <proto/exec.h>
#include <proto/graphics.h>
#include <proto/intuition.h>
#include <proto/utility.h>
#include <proto/asl.h>
#include <string.h>
#include "prism.h"
#include "prismint.h"
#include "p96api.h"
#include "composite.h"
#include "copyrow.h"

extern struct ExecBase *SysBase;
extern struct Library *UtilityBase;
extern struct IntuitionBase *IntuitionBase;

static struct Library *p96Base;
static char libName[] = "Picasso96API.library";
static char libId[] = "Picasso96API.library 2.500 (4.10.2026) Prism";

static UWORD told;
#define LOG(...) do { if (told < 200) { told++; dbg("p96: " __VA_ARGS__); } } while (0)

/* ---- formats -------------------------------------------------------- */

static const UBYTE rgbf2pf[RGBFB_MaxFormats] = {
    PF_COUNT, PF_CLUT8, PF_RGB24, PF_BGR24, PF_RGB565LE, PF_RGB555LE, PF_ARGB32,
    PF_COUNT /* ABGR: converted here */, PF_RGBA32, PF_BGRA32, PF_RGB565BE, PF_RGB555BE,
    PF_BGR565LE, PF_BGR555LE,
    /* the YUV 4:2:2 formats: PIP sources only, composed in software
     * (YUV411 is not: four pixels in five bits each) */
    PF_YUV_CGX, PF_COUNT /* YUV411 */, PF_COUNT /* YUV411PC */, PF_YUV_P96, PF_YUV_P96PC,
    PF_YUV_P96PA, PF_YUV_P96PAPC
};

static ULONG pf2rgbf(UBYTE fmt)
{
    ULONG i;
    for (i = 1; i < RGBFB_MaxFormats; i++)
        if (rgbf2pf[i] == fmt)
            return i;
    return RGBFB_NONE;
}

static UBYTE rgbf_bpp(ULONG f)
{
    switch (f) {
    case RGBFB_CLUT: return 1;
    case RGBFB_R8G8B8: case RGBFB_B8G8R8: return 3;
    case RGBFB_A8R8G8B8: case RGBFB_A8B8G8R8: case RGBFB_R8G8B8A8: case RGBFB_B8G8R8A8: return 4;
    case RGBFB_R5G6B5PC: case RGBFB_R5G5B5PC: case RGBFB_R5G6B5: case RGBFB_R5G5B5:
    case RGBFB_B5G6R5PC: case RGBFB_B5G5R5PC: return 2;
    case RGBFB_Y4U2V2: case RGBFB_YUV422: case RGBFB_YUV422PC:
    case RGBFB_YUV422PA: case RGBFB_YUV422PAPC: return 2;    /* 4:2:2: two bytes a pixel */
    }
    return 0;
}

static UBYTE bits_of(UBYTE fmt)
{
    switch (pf_bpp(fmt)) {
    case 1: return 8;
    case 3: return 24;
    case 4: return 32;
    }
    return (fmt == PF_RGB555LE || fmt == PF_RGB555BE || fmt == PF_BGR555LE) ? 15 : 16;
}

/* one pixel of a caller's buffer (direct colour formats) to 0x00RRGGBB */
static inline ULONG get_rgbf(ULONG f, const UBYTE *s)
{
    if (f == RGBFB_A8B8G8R8)
        return ((ULONG)s[3] << 16) | ((ULONG)s[2] << 8) | s[1];
    return pf_get(rgbf2pf[f], s);
}

static inline void put_rgbf(ULONG f, ULONG c, UBYTE *d)
{
    if (f == RGBFB_A8B8G8R8) {
        d[0] = 0; d[1] = c; d[2] = c >> 8; d[3] = c >> 16;
        return;
    }
    pf_put(rgbf2pf[f], c, d);
}

/* where a source pixel has its red, green and blue byte */
static BOOL rgbf_bytes(ULONG f, UBYTE *ro, UBYTE *go, UBYTE *bo)
{
    switch (f) {
    case RGBFB_R8G8B8: case RGBFB_R8G8B8A8: *ro = 0; *go = 1; *bo = 2; return TRUE;
    case RGBFB_B8G8R8: case RGBFB_B8G8R8A8: *ro = 2; *go = 1; *bo = 0; return TRUE;
    case RGBFB_A8R8G8B8: *ro = 1; *go = 2; *bo = 3; return TRUE;
    case RGBFB_A8B8G8R8: *ro = 3; *go = 2; *bo = 1; return TRUE;
    }
    return FALSE;
}

/* a colour into one pixel of a Prism bitmap */
static inline void put_pbm(struct PBitMap *p, UBYTE *d, ULONG rgb)
{
    if (p->bpp == 1)
        *d = pen_nearest(p->rgbTab, rgb);
    else
        pf_put(p->fmt, rgb, d);
}

static inline ULONG get_pbm(struct PBitMap *p, const UBYTE *s)
{
    if (p->bpp == 1)
        return p->rgbTab ? p->rgbTab[*s] : 0;
    return pf_get(p->fmt, s);
}

static inline ULONG be32(const UBYTE *b)
{
    return ((ULONG)b[0] << 24) | ((ULONG)b[1] << 16) | ((ULONG)b[2] << 8) | b[3];
}

static BOOL rp_ours(struct RastPort *rp)
{
    return rp && rp->BitMap && pbm_get(rp->BitMap);
}

/* ---- library housekeeping ------------------------------------------- */

static struct Library *L_Open(struct Library *base __asm("a6"))
{
    base->lib_OpenCnt++;
    base->lib_Flags &= ~LIBF_DELEXP;
    return base;
}

static BPTR L_Close(struct Library *base __asm("a6"))
{
    if (base->lib_OpenCnt)
        base->lib_OpenCnt--;
    return 0;
}

static BPTR L_Expunge(struct Library *base __asm("a6"))
{
    return 0;                   /* PrismD removes it when it quits */
}

static ULONG L_Null(void)
{
    return 0;
}

/* ---- bitmaps -------------------------------------------------------- */

static struct BitMap *P_AllocBitMap(ULONG w __asm("d0"), ULONG h __asm("d1"),
                                    ULONG depth __asm("d2"), ULONG flags __asm("d3"),
                                    struct BitMap *friend __asm("a0"), ULONG fmt __asm("d7"))
{
    struct BitMap *bm;
    UBYTE pf = fmt < RGBFB_MaxFormats ? rgbf2pf[fmt] : PF_COUNT;

    flags &= ~(ULONG)P96_BMF_USERPRIVATE & 0xffff;
    if (friend && pbm_get(friend)) {
        /* like its friend: same format, on the board if there is room.
         * BMF_MINPLANES keeps it so at any depth: without it, a bitmap
         * shallower than its friend is graphics.library's, planar */
        bm = AllocBitMap(w, h, depth, flags | BMF_MINPLANES, friend);
    } else if (pf != PF_COUNT) {
        /* a format of the caller's choosing: Prism's AllocBitMap patch
         * takes the request in CyberGraphX form (bit 7 + format in the top
         * byte) */
        bm = AllocBitMap(w, h, depth > 8 ? 8 : depth,
                         (flags & (BMF_CLEAR | BMF_DISPLAYABLE)) | 0x80 |
                         (pf_to_pixfmt(pf) << 24), NULL);
    } else {
        bm = AllocBitMap(w, h, depth > 8 ? 8 : depth, flags, friend);
    }
    LOG("AllocBitMap %lux%lux%lu flags %lx fmt %lu -> %lx\n", w, h, depth, flags, fmt, (ULONG)bm);
    return bm;
}

static void P_FreeBitMap(struct BitMap *bm __asm("a0"))
{
    if (bm)
        FreeBitMap(bm);
}

static ULONG P_GetBitMapAttr(struct BitMap *bm __asm("a0"), ULONG attr __asm("d0"))
{
    struct PBitMap *p = pbm_get(bm);
    ULONG r = 0;

    if (!bm)
        return 0;
    if (!p) {
        /* not one of ours: what graphics.library knows */
        switch (attr) {
        case P96BMA_WIDTH:  r = GetBitMapAttr(bm, BMA_WIDTH); break;
        case P96BMA_HEIGHT: r = GetBitMapAttr(bm, BMA_HEIGHT); break;
        case P96BMA_DEPTH: case P96BMA_BITSPERPIXEL: r = GetBitMapAttr(bm, BMA_DEPTH); break;
        case P96BMA_BYTESPERROW: r = bm->BytesPerRow; break;
        }
        return r;
    }
    switch (attr) {
    case P96BMA_WIDTH:         r = p->w; break;
    case P96BMA_HEIGHT:        r = p->h; break;
    case P96BMA_DEPTH:
    case P96BMA_BITSPERPIXEL:  r = bits_of(p->fmt); break;
    case P96BMA_MEMORY:        r = (ULONG)p->pix; break;
    case P96BMA_BYTESPERROW:   r = p->bpr; break;
    case P96BMA_BYTESPERPIXEL: r = p->bpp; break;
    case P96BMA_RGBFORMAT:     r = pf2rgbf(p->fmt); break;
    case P96BMA_ISP96:         r = TRUE; break;
    case P96BMA_ISONBOARD:     r = p->inVram ? TRUE : FALSE; break;
    case P96BMA_BOARDMEMBASE:  r = (ULONG)p->bd->vram; break;
    case P96BMA_BOARDIOBASE:
    case P96BMA_BOARDMEMIOBASE: r = (ULONG)p->bd->regs; break;
    }
    LOG("GetBitMapAttr %lx %lu -> %lx\n", (ULONG)bm, attr, r);
    return r;
}

/* The caller gets the pixels' address: they must not move (VRAM paging)
 * and no blit may be running until p96UnlockBitMap. */
static LONG P_LockBitMap(struct BitMap *bm __asm("a0"), UBYTE *buf __asm("a1"),
                         ULONG size __asm("d0"))
{
    struct PBitMap *p = pbm_get(bm);
    struct P96RenderInfo ri;

    LOG("LockBitMap %lx -> %s\n", (ULONG)bm, p ? "ours" : "not ours");
    if (!p)
        return 0;
    LOCK_FOR(p);
    p->locks++;
    if (p->inVram && p->bd->waitBlit)
        p->bd->waitBlit(p->bd);
    UNLOCK();
    ri.Memory = p->pix;
    ri.BytesPerRow = p->bpr;
    ri.pad = 0;
    ri.RGBFormat = pf2rgbf(p->fmt);
    if (buf)
        CopyMem(&ri, buf, size < sizeof(ri) ? size : sizeof(ri));
    return (LONG)p;
}

static void P_UnlockBitMap(struct BitMap *bm __asm("a0"), LONG handle __asm("d0"))
{
    struct PBitMap *p = (struct PBitMap *)handle;
    ObtainSemaphore(&lock);              /* unlocking touches no pixels... */
    if (p && pbm_get(bm) == p && p->locks)
        p->locks--;
    pixelGen++;                          /* ...but the client may have written them */
    UNLOCK();
}

/* ---- modes ---------------------------------------------------------- */

struct ModeFilter {
    ULONG minW, maxW, minH, maxH, minD, maxD, allowed, forbidden;
};

static void filter_tags(struct ModeFilter *f, struct TagItem *tags)
{
    f->minW = GetTagData(P96MA_MinWidth, 0, tags);
    f->maxW = GetTagData(P96MA_MaxWidth, 0xffff, tags);
    f->minH = GetTagData(P96MA_MinHeight, 0, tags);
    f->maxH = GetTagData(P96MA_MaxHeight, 0xffff, tags);
    f->minD = GetTagData(P96MA_MinDepth, 0, tags);
    f->maxD = GetTagData(P96MA_MaxDepth, 32, tags);
    f->allowed = GetTagData(P96MA_FormatsAllowed, ~0UL, tags);
    f->forbidden = GetTagData(P96MA_FormatsForbidden, 0, tags);
}

static BOOL mode_fits(const struct ModeFilter *f, const struct PrismModeInfo *mi)
{
    ULONG bits = bits_of(mi->fmt), ff = RGBFF(pf2rgbf(mi->fmt));
    return mi->w >= f->minW && mi->w <= f->maxW && mi->h >= f->minH && mi->h <= f->maxH &&
           bits >= f->minD && bits <= f->maxD && (ff & f->allowed) && !(ff & f->forbidden);
}

static ULONG P_BestModeIDTagList(struct TagItem *tags __asm("a0"))
{
    ULONG nw = GetTagData(P96BIDTAG_NominalWidth, 640, tags);
    ULONG nh = GetTagData(P96BIDTAG_NominalHeight, 480, tags);
    ULONG depth = GetTagData(P96BIDTAG_Depth, 8, tags);
    ULONG allowed = GetTagData(P96BIDTAG_FormatsAllowed, ~0UL, tags);
    ULONG forbidden = GetTagData(P96BIDTAG_FormatsForbidden, 0, tags);
    /* depth class: 1 = 8-bit, 2 = 15/16-bit, 3 = 24/32-bit */
    UBYTE want = depth > 16 ? 3 : depth > 8 ? 2 : 1, cls;
    ULONG i, best = INVALID_ID, bestArea, big = INVALID_ID, bigArea;
    struct PrismModeInfo mi;

    /* the smallest mode of that class at least the nominal size, else the
     * biggest of the class; true colour may fall back to 16-bit */
    for (cls = want; cls >= (want > 1 ? 2 : 1) && best == INVALID_ID; cls--) {
        bestArea = 0xffffffff;
        bigArea = 0;
        for (i = 0; prism_mode(i, &mi); i++) {
            ULONG area = (ULONG)mi.w * mi.h, ff = RGBFF(pf2rgbf(mi.fmt));
            if ((mi.bpp > 3 ? 3 : mi.bpp) != cls || !(ff & allowed) || (ff & forbidden))
                continue;
            if (mi.w >= nw && mi.h >= nh && area < bestArea) { best = mi.id; bestArea = area; }
            if (area > bigArea) { big = mi.id; bigArea = area; }
        }
        if (best == INVALID_ID)
            best = big;
    }
    LOG("BestModeID %lux%lu depth %lu -> %lx\n", nw, nh, depth, best);
    return best;
}

static ULONG req_filter(struct Hook *h __asm("a0"), APTR rq __asm("a2"), ULONG id __asm("a1"))
{
    struct PrismModeInfo mi;
    return prism_mode_by_id(id, &mi) && mode_fits(h->h_Data, &mi);
}

/* asl.library's screen mode requester, showing the Prism modes that fit */
static ULONG P_RequestModeIDTagList(struct TagItem *tags __asm("a0"))
{
    struct Library *AslBase;
    struct ScreenModeRequester *sm;
    struct ModeFilter f;
    struct Hook hook;
    ULONG id = INVALID_ID;
    ULONG initial = GetTagData(P96MA_DisplayID, INVALID_ID, tags);
    struct Screen *scr = (struct Screen *)GetTagData(P96MA_Screen, 0, tags);
    struct Window *win = (struct Window *)GetTagData(P96MA_Window, 0, tags);
    STRPTR pub = (STRPTR)GetTagData(P96MA_PubScreenName, 0, tags);

    filter_tags(&f, tags);
    memset(&hook, 0, sizeof(hook));
    hook.h_Entry = (ULONG (*)())req_filter;
    hook.h_Data = &f;
    if ((AslBase = OpenLibrary("asl.library", 38))) {
        struct TagItem at[] = {
            { ASLSM_TitleText, GetTagData(P96MA_WindowTitle, (ULONG)"Select a screen mode", tags) },
            { ASLSM_PositiveText, GetTagData(P96MA_OKText, (ULONG)"OK", tags) },
            { ASLSM_NegativeText, GetTagData(P96MA_CancelText, (ULONG)"Cancel", tags) },
            { ASLSM_FilterFunc, (ULONG)&hook },
            { initial != INVALID_ID ? ASLSM_InitialDisplayID : TAG_IGNORE, initial },
            { win ? ASLSM_Window : TAG_IGNORE, (ULONG)win },
            { scr ? ASLSM_Screen : TAG_IGNORE, (ULONG)scr },
            { pub ? ASLSM_PubScreenName : TAG_IGNORE, (ULONG)pub },
            { TAG_DONE, 0 }
        };
        if ((sm = AllocAslRequest(ASL_ScreenModeRequest, at))) {
            if (AslRequest(sm, NULL))
                id = sm->sm_DisplayID;
            FreeAslRequest(sm);
        }
        CloseLibrary(AslBase);
    }
    LOG("RequestModeID -> %lx\n", id);
    return id == INVALID_ID ? 0 : id;      /* 0 = cancelled, as callers test */
}

static struct List *P_AllocModeListTagList(struct TagItem *tags __asm("a0"))
{
    struct ModeFilter f;
    struct PrismModeInfo mi;
    struct List *l;
    ULONG i;

    filter_tags(&f, tags);
    if (!(l = AllocVec(sizeof(*l), MEMF_PUBLIC | MEMF_CLEAR)))
        return NULL;
    l->lh_Head = (struct Node *)&l->lh_Tail;
    l->lh_TailPred = (struct Node *)&l->lh_Head;
    for (i = 0; prism_mode(i, &mi); i++) {
        struct P96ModeNode *n;
        if (!mode_fits(&f, &mi) || !(n = AllocVec(sizeof(*n), MEMF_PUBLIC | MEMF_CLEAR)))
            continue;
        strncpy(n->Description, mi.name, P96_MODENAMELENGTH - 1);
        n->Node.ln_Name = n->Description;
        n->Width = mi.w;
        n->Height = mi.h;
        n->Depth = bits_of(mi.fmt);
        n->DisplayID = mi.id;
        AddTail(l, &n->Node);
    }
    return l;
}

static void P_FreeModeList(struct List *l __asm("a0"))
{
    struct Node *n;
    if (!l)
        return;
    while ((n = RemHead(l)))
        FreeVec(n);
    FreeVec(l);
}

static ULONG P_GetModeIDAttr(ULONG id __asm("d0"), ULONG attr __asm("d1"))
{
    struct PrismModeInfo mi;
    ULONG r = 0;

    if (prism_mode_by_id(id, &mi)) {
        switch (attr) {
        case P96IDA_WIDTH:          r = mi.w; break;
        case P96IDA_HEIGHT:         r = mi.h; break;
        case P96IDA_DEPTH:
        case P96IDA_BITSPERPIXEL:   r = bits_of(mi.fmt); break;
        case P96IDA_BYTESPERPIXEL:  r = mi.bpp; break;
        case P96IDA_RGBFORMAT:      r = pf2rgbf(mi.fmt); break;
        case P96IDA_ISP96:          r = TRUE; break;
        case P96IDA_BOARDNUMBER:    r = PRISM_ID_CARD(id); break;
        case P96IDA_STDBYTESPERROW: r = ((ULONG)mi.w * mi.bpp + 7) & ~7UL; break;
        case P96IDA_BOARDNAME:      r = (ULONG)cards[PRISM_ID_CARD(id)].b->name; break;
        case P96IDA_COMPATIBLEFORMATS: r = RGBFF(pf2rgbf(mi.fmt)); break;
        }
    }
    LOG("GetModeIDAttr %lx %lu -> %lx\n", id, attr, r);
    return r;
}

/* ---- screens -------------------------------------------------------- */

/* P96SA_Left .. P96SA_VideoControl, in order */
static const Tag saMap[] = {
    SA_Left, SA_Top, SA_Width, SA_Height, SA_Depth, SA_DetailPen, SA_BlockPen, SA_Title,
    SA_Colors, SA_ErrorCode, SA_Font, SA_SysFont, SA_Type, SA_BitMap, SA_PubName, SA_PubSig,
    SA_PubTask, SA_DisplayID, SA_DClip, SA_ShowTitle, SA_Behind, SA_Quiet, SA_AutoScroll,
    SA_Pens, SA_SharePens, SA_BackFill, SA_Colors32, SA_VideoControl
};
#define NSA (sizeof(saMap) / sizeof(saMap[0]))

static struct Screen *P_OpenScreenTagList(struct TagItem *tags __asm("a0"))
{
    struct TagItem out[NSA + 10], *ti, *tl = tags;
    ULONG n = 0, id = INVALID_ID, w = 640, h = 480, depth = 8, fmt = RGBFB_NONE;
    BOOL haveW = FALSE, haveH = FALSE;
    struct Screen *s;

    while ((ti = NextTagItem(&tl))) {
        ULONG k = ti->ti_Tag - P96SA_Left;
        if (ti->ti_Tag < P96SA_Left || ti->ti_Tag > P96SA_ConstantByteSwapping) {
            /* an Intuition tag among them passes through */
            if (n < NSA + 4) { out[n].ti_Tag = ti->ti_Tag; out[n++].ti_Data = ti->ti_Data; }
            continue;
        }
        switch (ti->ti_Tag) {
        case P96SA_Width:     w = ti->ti_Data; haveW = TRUE; break;
        case P96SA_Height:    h = ti->ti_Data; haveH = TRUE; break;
        case P96SA_Depth:     depth = ti->ti_Data; break;
        case P96SA_DisplayID: id = ti->ti_Data; break;
        case P96SA_RGBFormat: fmt = ti->ti_Data; break;
        case P96SA_NoSprite:             /* open_prism_screen looks for it; Intuition skips it */
            if (n < NSA + 4) { out[n].ti_Tag = P96SA_NoSprite; out[n++].ti_Data = ti->ti_Data; }
            break;
        case P96SA_Exclusive:
            if (n < NSA + 4) { out[n].ti_Tag = SA_Exclusive; out[n++].ti_Data = ti->ti_Data; }
            break;
        default:
            if (k < NSA && n < NSA + 4) { out[n].ti_Tag = saMap[k]; out[n++].ti_Data = ti->ti_Data; }
            /* NoMemory, RenderFunc, SaveFunc, UserData, Alignment,
             * FixedScreen, ConstantBytesPerRow, ConstantByteSwapping: Prism
             * screens have fixed rows and byte order anyway */
        }
    }
    if (id == INVALID_ID) {
        struct TagItem bt[] = {
            { P96BIDTAG_NominalWidth, w }, { P96BIDTAG_NominalHeight, h },
            { P96BIDTAG_Depth, depth },
            { fmt != RGBFB_NONE ? P96BIDTAG_FormatsAllowed : TAG_IGNORE, RGBFF(fmt) },
            { TAG_DONE, 0 }
        };
        id = P_BestModeIDTagList(bt);
        if (id == INVALID_ID && fmt != RGBFB_NONE) {
            bt[3].ti_Tag = TAG_IGNORE;       /* no mode in that format: any */
            id = P_BestModeIDTagList(bt);
        }
    }
    if (id == INVALID_ID)
        return NULL;
    out[n].ti_Tag = SA_DisplayID; out[n++].ti_Data = id;
    out[n].ti_Tag = SA_Depth;     out[n++].ti_Data = depth > 8 ? 8 : depth;
    if (haveW) { out[n].ti_Tag = SA_Width;  out[n++].ti_Data = w; }
    if (haveH) { out[n].ti_Tag = SA_Height; out[n++].ti_Data = h; }
    out[n].ti_Tag = TAG_DONE;
    s = OpenScreenTagList(NULL, out);
    LOG("OpenScreen %lux%lu depth %lu fmt %lu id %lx -> %lx\n", w, h, depth, fmt, id, (ULONG)s);
    return s;
}

static BOOL P_CloseScreen(struct Screen *s __asm("a0"))
{
    return s ? CloseScreen(s) : FALSE;
}

/* ---- pixel arrays --------------------------------------------------- */

struct ArrCtx {
    UBYTE *mem;                  /* caller's buffer                        */
    LONG   mod;
    ULONG  fmt;                  /* its RGBFB_ format                      */
    UBYTE  bpp;
    WORD   sx, sy;               /* buffer pixel of rp (dx, dy)            */
    WORD   dx, dy;
    /* true colour planes (p96Write/ReadTrueColorData) */
    const struct P96TrueColorInfo *tci;
};

#define rowbuf PRISM_ROWBUF        /* 4096 * 4 bytes, see prismint.h */

static void wr_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                  WORD ox, WORD oy, void *ctx)
{
    struct ArrCtx *a = ctx;
    WORD y, x, n = bx1 - bx0 + 1;
    UBYTE ro = 0, go = 0, bo = 0;
    BOOL bytes = !a->tci && rgbf_bytes(a->fmt, &ro, &go, &bo);

    if (n > 4096) n = 4096;
    for (y = by0; y <= by1; y++) {
        LONG srow = a->sy + (y - oy - a->dy), scol = a->sx + (bx0 - ox - a->dx);
        UBYTE *row = p->pix + (ULONG)y * p->bpr + (ULONG)bx0 * p->bpp, *d = rowbuf;

        if (a->tci) {
            const struct P96TrueColorInfo *t = a->tci;
            ULONG off = (ULONG)srow * t->BytesPerRow + (ULONG)scol * t->PixelDistance;
            const UBYTE *r = t->RedData + off, *g = t->GreenData + off, *b = t->BlueData + off;
            for (x = 0; x < n; x++, d += p->bpp, r += t->PixelDistance,
                 g += t->PixelDistance, b += t->PixelDistance)
                put_pbm(p, d, ((ULONG)*r << 16) | ((ULONG)*g << 8) | *b);
        } else {
            const UBYTE *s = a->mem + srow * a->mod + scol * a->bpp;
            if (a->fmt < RGBFB_MaxFormats && rgbf2pf[a->fmt] == p->fmt) {
                /* same format: the bytes as they are */
                CopyMem((APTR)s, row, (ULONG)n * p->bpp);
                continue;
            }
            if (bytes && row_from_rgb(p->fmt, s, a->bpp, ro, go, bo, d, n)) {
                copy_row(rowbuf, row, (ULONG)n * p->bpp);
                continue;
            }
            if (a->fmt == RGBFB_CLUT) {
                /* pens, through the bitmap's palette */
                if (p->bpp == 2 && p->penTab)
                    for (x = 0; x < n; x++) ((UWORD *)d)[x] = p->penTab[s[x]];
                else
                    for (x = 0; x < n; x++, d += p->bpp)
                        pf_put(p->fmt, p->rgbTab ? p->rgbTab[s[x]] : 0, d);
            } else {
                for (x = 0; x < n; x++, s += a->bpp, d += p->bpp)
                    put_pbm(p, d, get_rgbf(a->fmt, s));
            }
        }
        CopyMem(rowbuf, row, (ULONG)n * p->bpp);
    }
}

static void rd_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                  WORD ox, WORD oy, void *ctx)
{
    struct ArrCtx *a = ctx;
    WORD y, x, n = bx1 - bx0 + 1;
    UBYTE ro = 0, go = 0, bo = 0;
    BOOL bytes = !a->tci && rgbf_bytes(a->fmt, &ro, &go, &bo);

    for (y = by0; y <= by1; y++) {
        LONG drow = a->sy + (y - oy - a->dy), dcol = a->sx + (bx0 - ox - a->dx);
        const UBYTE *s = p->pix + (ULONG)y * p->bpr + (ULONG)bx0 * p->bpp;

        if (a->tci) {
            const struct P96TrueColorInfo *t = a->tci;
            ULONG off = (ULONG)drow * t->BytesPerRow + (ULONG)dcol * t->PixelDistance;
            UBYTE *r = t->RedData + off, *g = t->GreenData + off, *b = t->BlueData + off;
            for (x = 0; x < n; x++, s += p->bpp, r += t->PixelDistance,
                 g += t->PixelDistance, b += t->PixelDistance) {
                ULONG c = get_pbm(p, s);
                *r = c >> 16; *g = c >> 8; *b = c;
            }
        } else {
            UBYTE *d = a->mem + drow * a->mod + dcol * a->bpp;
            if (a->fmt < RGBFB_MaxFormats && rgbf2pf[a->fmt] == p->fmt)
                CopyMem((APTR)s, d, (ULONG)n * p->bpp);
            else if (a->fmt == RGBFB_CLUT)
                for (x = 0; x < n; x++, s += p->bpp)
                    d[x] = p->bpp == 1 ? *s : pen_nearest(p->rgbTab, pf_get(p->fmt, s));
            else if (bytes)
                row_to_rgb(p, s, a->bpp, ro, go, bo, d, n);
            else
                for (x = 0; x < n; x++, s += p->bpp, d += a->bpp)
                    put_rgbf(a->fmt, get_pbm(p, s), d);
        }
    }
}

static BOOL arr_ok(const struct P96RenderInfo *ri, struct ArrCtx *a)
{
    if (!ri || !ri->Memory || ri->RGBFormat >= RGBFB_MaxFormats || !(a->bpp = rgbf_bpp(ri->RGBFormat)))
        return FALSE;
    if (PF_IS_YUV(rgbf2pf[ri->RGBFormat]))
        return FALSE;                    /* YUV sources are written directly, not as RGB arrays */
    a->mem = ri->Memory;
    a->mod = ri->BytesPerRow;
    a->fmt = ri->RGBFormat;
    a->tci = NULL;
    return TRUE;
}

static void P_WritePixelArray(struct P96RenderInfo *ri __asm("a0"), UWORD sx __asm("d0"),
                              UWORD sy __asm("d1"), struct RastPort *rp __asm("a1"),
                              UWORD dx __asm("d2"), UWORD dy __asm("d3"),
                              UWORD w __asm("d4"), UWORD h __asm("d5"))
{
    struct ArrCtx a;

    LOG("WritePixelArray %ux%u fmt %lu\n", w, h, ri ? ri->RGBFormat : 0);
    if (!w || !h || !arr_ok(ri, &a))
        return;
    if (!rp_ours(rp)) {
        /* a native screen: pens only, the system's way */
        if (rp && a.fmt == RGBFB_CLUT)
            WriteChunkyPixels(rp, dx, dy, dx + w - 1, dy + h - 1,
                              a.mem + (LONG)sy * a.mod + sx, a.mod);
        return;
    }
    a.sx = sx; a.sy = sy; a.dx = dx; a.dy = dy;
    clip_rp(rp, dx, dy, dx + w - 1, dy + h - 1, wr_cb, &a);
}

static void P_ReadPixelArray(struct P96RenderInfo *ri __asm("a0"), UWORD dx __asm("d0"),
                             UWORD dy __asm("d1"), struct RastPort *rp __asm("a1"),
                             UWORD sx __asm("d2"), UWORD sy __asm("d3"),
                             UWORD w __asm("d4"), UWORD h __asm("d5"))
{
    struct ArrCtx a;

    LOG("ReadPixelArray %ux%u fmt %lu\n", w, h, ri ? ri->RGBFormat : 0);
    if (!w || !h || !arr_ok(ri, &a) || !rp_ours(rp))
        return;
    a.sx = dx; a.sy = dy; a.dx = sx; a.dy = sy;
    clip_rp(rp, sx, sy, sx + w - 1, sy + h - 1, rd_cb, &a);
}

static void P_WriteTrueColorData(struct P96TrueColorInfo *tci __asm("a0"), UWORD sx __asm("d0"),
                                 UWORD sy __asm("d1"), struct RastPort *rp __asm("a1"),
                                 UWORD dx __asm("d2"), UWORD dy __asm("d3"),
                                 UWORD w __asm("d4"), UWORD h __asm("d5"))
{
    struct ArrCtx a;

    if (!tci || !w || !h || !rp_ours(rp))
        return;
    a.tci = tci; a.mem = NULL; a.mod = 0; a.fmt = RGBFB_NONE; a.bpp = 0;
    a.sx = sx; a.sy = sy; a.dx = dx; a.dy = dy;
    clip_rp(rp, dx, dy, dx + w - 1, dy + h - 1, wr_cb, &a);
}

static void P_ReadTrueColorData(struct P96TrueColorInfo *tci __asm("a0"), UWORD dx __asm("d0"),
                                UWORD dy __asm("d1"), struct RastPort *rp __asm("a1"),
                                UWORD sx __asm("d2"), UWORD sy __asm("d3"),
                                UWORD w __asm("d4"), UWORD h __asm("d5"))
{
    struct ArrCtx a;

    if (!tci || !w || !h || !rp_ours(rp))
        return;
    a.tci = tci; a.mem = NULL; a.mod = 0; a.fmt = RGBFB_NONE; a.bpp = 0;
    a.sx = dx; a.sy = dy; a.dx = sx; a.dy = sy;
    clip_rp(rp, sx, sy, sx + w - 1, sy + h - 1, rd_cb, &a);
}

/* ---- single colours ------------------------------------------------- */

struct ColCtx { ULONG rgb; ULONG got; };

static void fill_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                    WORD ox, WORD oy, void *ctx)
{
    struct ColCtx *c = ctx;
    WORD y, x, n = bx1 - bx0 + 1;
    UBYTE px[4] = { 0, 0, 0, 0 };

    /* on the card where it can: 8- and 16-bit fills, 32-bit on a blitter
     * that takes 4-byte pixels */
    put_pbm(p, px, c->rgb);
    if (p->inVram && BOARD_CAN(p->bd, fill) && (LONG)n * (by1 - by0 + 1) >= 12 &&
        (p->bpp <= 2 || (p->bpp == 3 && (p->bd->flags & PBF_BLIT_24)) ||
         (p->bpp == 4 && (p->bd->flags & PBF_BLIT_32)))) {
        ULONG v = p->bpp == 1 ? px[0] :
                  p->bpp == 2 ? (((ULONG)px[0] << 8) | px[1]) :
                  p->bpp == 3 ? (((ULONG)px[0] << 16) | ((ULONG)px[1] << 8) | px[2]) :
                  be32(px);
        if (pbm_fill(p,p->bpp,bx0,by0,n,by1-by0+1,v) == PR_DONE) return;
    }
    if (n > 4096) n = 4096;
    for (x = 0; x < n; x++)
        memcpy(rowbuf + (ULONG)x * p->bpp, px, p->bpp);
    for (y = by0; y <= by1; y++)
        CopyMem(rowbuf, p->pix + (ULONG)y * p->bpr + (ULONG)bx0 * p->bpp, (ULONG)n * p->bpp);
}

static void get_cb(struct PBitMap *p, WORD bx0, WORD by0, WORD bx1, WORD by1,
                   WORD ox, WORD oy, void *ctx)
{
    struct ColCtx *c = ctx;
    c->got = get_pbm(p, p->pix + (ULONG)by0 * p->bpr + (ULONG)bx0 * p->bpp);
}

static ULONG P_WritePixel(struct RastPort *rp __asm("a1"), UWORD x __asm("d0"),
                          UWORD y __asm("d1"), ULONG colour __asm("d2"))
{
    struct ColCtx c;
    if (!rp_ours(rp))
        return (ULONG)-1;
    c.rgb = colour & 0xffffff;
    clip_rp_q(rp, x, y, x, y, fill_cb, &c, TRUE);
    return 0;
}

static ULONG P_ReadPixel(struct RastPort *rp __asm("a1"), UWORD x __asm("d0"), UWORD y __asm("d1"))
{
    struct ColCtx c;
    c.got = 0;
    if (rp_ours(rp))
        clip_rp_q(rp, x, y, x, y, get_cb, &c, TRUE);
    return c.got;
}

static void P_RectFill(struct RastPort *rp __asm("a1"), UWORD x0 __asm("d0"), UWORD y0 __asm("d1"),
                       UWORD x1 __asm("d2"), UWORD y1 __asm("d3"), ULONG colour __asm("d4"))
{
    struct ColCtx c;
    if (!rp_ours(rp) || x1 < x0 || y1 < y0)
        return;
    c.rgb = colour & 0xffffff;
    clip_rp(rp, x0, y0, x1, y1, fill_cb, &c);
}

/* a colour as one pixel of a format, the way the 68k would store it */
static ULONG P_EncodeColor(ULONG fmt __asm("d0"), ULONG colour __asm("d1"))
{
    UBYTE px[4] = { 0, 0, 0, 0 };
    if (fmt >= RGBFB_MaxFormats || rgbf_bpp(fmt) < 2)
        return colour;
    put_rgbf(fmt, colour & 0xffffff, px);
    switch (rgbf_bpp(fmt)) {
    case 2: return ((ULONG)px[0] << 8) | px[1];
    case 3: return ((ULONG)px[0] << 16) | ((ULONG)px[1] << 8) | px[2];
    }
    return be32(px);
}

/* ---- picture-in-picture memory windows ------------------------------- */
struct PrismPIP {
    struct PrismPIP *next;
    struct Window *window;
    struct PBitMap *source;
    struct RastPort rp;
    ULONG palette[256];
    LONG left,top,width,height,rel,brightness;
    LONG clipleft,cliptop,clipwidth,clipheight;
    /* a video layer the board can show itself (overlaySet): hw says it may,
     * hwOn that the board is showing it now (then the compositor leaves it
     * alone); ov is what the board was last told, hwRetry ticks until a
     * refused set is tried again */
    UBYTE hw,hwOn,hwRetry;
    LONG keyPen;
    struct PrismOverlay ov;
};
static struct PrismPIP *pips;

/* the pixel a pen is drawn as on a 16- or 32-bit screen, as it lies in VRAM */
static void pen_bytes(struct PBitMap *scr,LONG pen,UBYTE *out)
{
    out[0]=out[1]=out[2]=out[3]=0;
    if(pen<0 || pen>255) return;
    if(scr->bpp==2) {
        UWORD v=scr->penTab ? scr->penTab[pen] : 0;
        out[0]=v>>8;out[1]=v;
    } else if(scr->bpp==4)
        composite_put(scr,out,scr->rgbTab ? scr->rgbTab[pen] : 0);
}

/* the board shows a layer when it has an overlay, the layer's frames are in
 * its VRAM in a format the firmware takes, the screen is 16- or 32-bit and
 * the player paints a colour key */
static BOOL pip_hw_possible(struct PrismPIP *p,struct PBitMap *scr)
{
    return prism_hw_overlay() && scr && scr->bd->overlaySet && p->source->inVram &&
           p->source->card==scr->card && (scr->bpp==2 || scr->bpp==4) &&
           PF_IS_YUV(p->source->fmt) && p->source->fmt!=PF_YUV_YUYV;
}

/* without a colour key the board would paint the whole rectangle, over
 * any window on top of the player's: only an unobscured window (one
 * ClipRect, not obscured) may go to the board then. 1 clear, 0 covered,
 * -1 the layer is busy (being drawn into): no answer this frame */
static WORD pip_window_clear(struct Window *w)
{
    struct Layer *l=w->WLayer;
    WORD clear;
    if(!l) return 0;
    if(!AttemptSemaphore(&l->Lock)) return -1;
    clear=l->ClipRect && !l->ClipRect->Next && !l->ClipRect->obscured;
    ReleaseSemaphore(&l->Lock);
    return clear;
}

/* the PIP each board's overlay shows (one overlay per board): only its
 * owner may take it down, so a second layer on the same board stays on
 * the compositor instead of switching the first one off */
static struct PrismPIP *ovOwner[2];

static void pip_hw_off(struct PrismPIP *p)
{
    UWORD k;
    for(k=0;k<2;k++)
        if(ovOwner[k]==p) {
            p->source->bd->overlayOff(p->source->bd);
            ovOwner[k]=NULL;
        }
    if(p->hwOn) { p->hwOn=0;pipGen++; }
}

/* The lines of the display a screen is seen on, y0 to y1-1, on a board that
 * shows a drag by its bands: from its own top down to the nearest screen in
 * front of it. FALSE: it is not on display, or shows as black (present.c: one
 * of another size than the front's). *y is where its line 0 is. Lock held. */
static BOOL pip_seen(struct PrismCard *c,struct Screen *screen,struct PBitMap *scr,
                     LONG *y,LONG *y0,LONG *y1)
{
    struct PBitMap *front,*back;
    WORD top,backTop;
    UWORD width,height;
    struct Screen *s=prism_display_layers(c,&front,&back,&top,&backTop,&width,&height),*first=s;
    LONG limit=height;
    if(!s) return FALSE;
    if(s==screen) *y=prism_dragging() && top>0 ? top : 0;
    else {
        if(!prism_dragging()) return FALSE;
        for(;s && s!=screen;s=prism_back_screen(c,s)) if(s->TopEdge<limit) limit=s->TopEdge;
        if(!s || s->Width!=first->Width || s->Height!=first->Height) return FALSE;
        *y=s->TopEdge;
    }
    if(screen==first ? !pbm_is_shown(scr) : prism_screen_bitmap(c,screen)!=scr) return FALSE;
    *y0=*y<0 ? 0 : *y;*y1=limit;
    return *y1>*y0;
}

/* Fewer rows than this of a layer are not worth a refusal, which would have
 * the whole display composed for a strip at the edge of a dragged screen. */
#define PIP_CUT_MIN 16

/* Cuts a layer to the lines y0 to y1-1 of the display, its source with it.
 * FALSE: nothing left to show. The source is rounded down, so that a cut layer
 * is never shrunk more than the whole one. */
static BOOL pip_cut(struct PrismOverlay *o,LONG y0,LONG y1)
{
    LONG first=o->dstY<y0 ? y0 : o->dstY,end=(LONG)o->dstY+o->dstH,skip,rows;
    if(end>y1) end=y1;
    if(first==o->dstY && end==(LONG)o->dstY+o->dstH) return TRUE;
    if(end<=first) return FALSE;
    skip=(first-o->dstY)*o->srcH/o->dstH;
    rows=(end-first)*o->srcH/o->dstH;
    if(rows<PIP_CUT_MIN) return FALSE;
    o->srcOff+=(ULONG)skip*o->srcPitch;o->srcH=rows;
    o->dstY=first;o->dstH=end-first;
    return TRUE;
}

/* once a frame (PrismD's loop): a layer the board may show follows its
 * window; while the screen is not the one the board scans out (behind,
 * dragged, composed) it falls back to the compositor. A board with setBands
 * shows it on a screen behind too, cut to what is seen of that screen; bands:
 * those boards, before the display is laid out, or the others, after it. */
void p96_pip_hw_tick(BOOL bands)
{
    struct PrismPIP *p;
    if(!pips) return;
    LOCK();
    for(p=pips;p;p=p->next) {
        struct Window *w=p->window;
        struct PBitMap *scr;
        struct PrismBoard *bd;
        struct PrismOverlay o;
        LONG iw,ih,ix,iy,left,top,width,height,drop;
        UBYTE k;
        LONG seen0=0,seen1=0;
        WORD clear=1;
        if(!p->hw || !w || (p->source->bd->setBands!=NULL)!=bands) continue;
        scr=pbm_get(w->WScreen->RastPort.BitMap);
        bd=p->source->bd;
        if(!scr || scr->bd!=bd) { pip_hw_off(p); continue; }
        k=scr->card->index;
        if(!bands && ovOwner[k] && ovOwner[k]!=p) continue;     /* the board shows another layer: this one is composed */
        if(p->keyPen<0 && (clear=pip_window_clear(w))<0) continue;   /* layer busy: keep what is shown */
        /* a screen dragged down: the overlay goes down with it (it is placed
         * on the display) and stays on, split or composed - the compositor
         * leaves a layer the board shows alone. Switching it off for the
         * drag would hand the compositor frames a card writes in its own
         * layout (ZZPlay's direct overlay: a green box) */
        drop=prism_dragging() && w->WScreen->TopEdge>0 ? w->WScreen->TopEdge : 0;
        if(bands) {
            /* (the key counts on the front screen only: PrismBoard.setBands) */
            if(!clear || !pip_seen(scr->card,w->WScreen,scr,&drop,&seen0,&seen1) ||
               (p->keyPen>=0 && !pbm_is_shown(scr))) { pip_hw_off(p); continue; }
        } else if(!pbm_is_shown(scr) || !clear) { pip_hw_off(p); continue; }
        iw=w->Width-w->BorderLeft-w->BorderRight;ih=w->Height-w->BorderTop-w->BorderBottom;
        ix=w->LeftEdge+w->BorderLeft;iy=w->TopEdge+w->BorderTop;
        left=ix+p->left+((p->rel&PIPRel_Right)?iw:0);
        top=iy+p->top+((p->rel&PIPRel_Bottom)?ih:0);
        width=p->width+((p->rel&PIPRel_Width)?iw:0);
        height=p->height+((p->rel&PIPRel_Height)?ih:0);
        /* (dragged down past the display's bottom: the compositor clips it) */
        if(!bands && drop && top+drop+height>scr->h) { pip_hw_off(p); continue; }
        /* the board shows the whole rectangle: one reaching past the window's
         * inner box (negative indents) or starting half way into a YUV pair
         * (an odd clipleft) stays on the compositor, which clips and pairs */
        if(width<=0 || height<=0 || width>32767 || height>32767 || p->clipwidth<=0 || p->clipheight<=0 ||
           p->clipleft<0 || p->cliptop<0 || p->clipwidth>p->source->w-p->clipleft ||
           p->clipheight>p->source->h-p->cliptop || (p->clipleft&1) ||
           left<ix || top<iy || left+width>ix+iw || top+height>iy+ih) {
            pip_hw_off(p);
            continue;
        }
        memset(&o,0,sizeof(o));
        o.srcOff=p->source->vramOff+(ULONG)p->cliptop*p->source->bpr+(ULONG)p->clipleft*p->source->bpp;
        o.srcPitch=p->source->bpr;
        o.srcW=p->clipwidth;o.srcH=p->clipheight;
        o.srcFormat=p->source->fmt;
        o.keyed=p->keyPen>=0;
        o.screenBpp=scr->bpp;
        if(o.keyed) pen_bytes(scr,p->keyPen,o.key);
        o.dstX=left;o.dstY=top+drop;o.dstW=width;o.dstH=height;
        if(bands && !pip_cut(&o,seen0,seen1)) {
            /* out of sight: nothing for the board, nor for the compositor */
            if(ovOwner[k]==p) { bd->overlayOff(bd);ovOwner[k]=NULL; }
            if(!p->hwOn) { p->hwOn=1;pipGen++; }
            continue;
        }
        if(bands && ovOwner[k] && ovOwner[k]!=p) { pip_hw_off(p); continue; }
        if(p->hwOn && ovOwner[k]==p && !memcmp(&o,&p->ov,sizeof(o))) continue;
        if(p->hwRetry) { p->hwRetry--; continue; }
        if(bd->overlaySet(bd,&o)) {
            p->ov=o;
            ovOwner[k]=p;
            if(!p->hwOn) { p->hwOn=1;pipGen++; }
        } else {
            pip_hw_off(p);
            p->hwRetry=50;                  /* a second a frame later */
        }
    }
    UNLOCK();
}

static struct PrismPIP *pip_find(struct Window *w)
{
    struct PrismPIP *p;
    for(p=pips;p;p=p->next) if(p->window==w) return p;
    return NULL;
}
static LONG pip_set(struct PrismPIP *p,struct TagItem *tags)
{
    struct TagItem *ti,*next=tags;
    LONG count=0;
    while((ti=NextTagItem(&next))) {
        LONG v=ti->ti_Data;
        LONG geometry=v < -32768 ? -32768 : v > 32767 ? 32767 : v;
        switch(ti->ti_Tag) {
        case P96PIP_Brightness: p->brightness=v<-255 ? -255 : v>255 ? 255 : v;break;
        case P96PIP_Left:p->left=geometry;break;
        case P96PIP_Top:p->top=geometry;break;
        case P96PIP_Width:p->width=geometry;break;
        case P96PIP_Height:p->height=geometry;break;
        case P96PIP_Relativity:p->rel=v;break;
        case P96PIP_ClipLeft:p->clipleft=geometry;break;
        case P96PIP_ClipTop:p->cliptop=geometry;break;
        case P96PIP_ClipWidth:p->clipwidth=geometry;break;
        case P96PIP_ClipHeight:p->clipheight=geometry;break;
        case P96PIP_Colors: {
            struct ColorSpec *cs=(APTR)v; UWORD n;
            for(n=0;cs && n<256 && cs[n].ColorIndex>=0;n++) {
                UWORD index=cs[n].ColorIndex;
                if(index<256) p->palette[index]=((cs[n].Red&15)*17UL<<16)|
                    ((cs[n].Green&15)*17UL<<8)|(cs[n].Blue&15)*17UL;
            }
            break;
        }
        case P96PIP_Colors32: break; /* applied after every Colors tag */
        default:continue;
        }
        count++;
    }
    /* The P96 API gives Colors32 precedence independent of tag order. */
    next=tags;
    while((ti=NextTagItem(&next))) if(ti->ti_Tag==P96PIP_Colors32) {
        ULONG *cs=(APTR)ti->ti_Data; UWORD runs;
        for(runs=0;cs && *cs && runs<256;runs++) {
            ULONG n=*cs>>16,index=*cs++&65535,i;
            if(n>256 || index+n>256) break;
            for(i=0;i<n;i++,cs+=3)
                p->palette[index+i]=((cs[0]>>8)&0xff0000)|((cs[1]>>16)&0xff00)|(cs[2]>>24);
        }
    }
    return count;
}
static struct Window *P_PIP_OpenTagList(struct TagItem *tags __asm("a0"))
{
    ULONG *err=(APTR)GetTagData(P96PIP_ErrorCode,0,tags);
    ULONG sw=GetTagData(P96PIP_SourceWidth,0,tags),sh=GetTagData(P96PIP_SourceHeight,0,tags);
    ULONG format=GetTagData(P96PIP_SourceFormat,RGBFB_R5G6B5PC,tags);
    struct PrismPIP *p=NULL;
    struct PBitMap *screen;
    ULONG error=PIPERR_BADDIMENSIONS;
    UWORD i;
    if(!sw || !sh || sw>4096 || sh>4096 || format>=RGBFB_MaxFormats || rgbf2pf[format]==PF_COUNT)
        goto fail;
    if(PF_IS_YUV(rgbf2pf[format]) && (sw&1))
        goto fail;                          /* two pixels share a longword */
    error=PIPERR_NOTAVAILABLE;
    if(GetTagData(P96PIP_Type,PIPT_MemoryWindow,tags)!=PIPT_MemoryWindow ||
       GetTagData(P96PIP_NoMemory,0,tags) || GetTagData(P96PIP_RenderFunc,0,tags) ||
       GetTagData(P96PIP_SaveFunc,0,tags)) goto fail;
    error=PIPERR_NOMEMORY;
    p=AllocVec(sizeof(*p),MEMF_PUBLIC|MEMF_CLEAR);
    if(!p) goto fail;
    p->source=pbm_new(&cards[0],sw,sh,8,rgbf2pf[format],NULL,FALSE,TRUE);   /* fast RAM */
    if(!p->source) goto fail;
    p->source->rgbTab=p->palette;
    for(i=0;i<256;i++)p->palette[i]=i*0x010101UL;
    InitRastPort(&p->rp);p->rp.BitMap=p->source->bm;
    p->rel=PIPRel_Width|PIPRel_Height;
    p->clipwidth=sw;p->clipheight=sh;
    pip_set(p,tags);
    error=PIPERR_NOWINDOW;
    p->window=OpenWindowTagList(NULL,tags);
    if(!p->window) goto fail;
    error=PIPERR_ATTACHFAIL;
    screen=pbm_get(p->window->WScreen->RastPort.BitMap);
    if(!screen || prism_screen_autoscroll(p->window->WScreen))goto fail;   /* an oversized screen is not composed */
    /* a YUV source the board can show itself (the ZZ9000's overlay) goes
     * into its VRAM, as a video layer's does: Picasso96 keeps PIP sources
     * there, and a card that writes the frames on its own (ZZPlay's direct
     * overlay) finds them there only. Else, or with VRAM short, fast RAM
     * and the compositor (which reads a VRAM source back when it has to
     * draw the layer itself) */
    p->keyPen=-1;
    if(prism_hw_overlay() && screen->bd->overlaySet && (screen->bpp==2 || screen->bpp==4) &&
       PF_IS_YUV(p->source->fmt) && p->source->fmt!=PF_YUV_YUYV) {
        struct PBitMap *v=pbm_new(screen->card,sw,sh,8,p->source->fmt,NULL,2,TRUE);
        if(v) {
            pbm_free(p->source);
            p->source=v;v->rgbTab=p->palette;p->rp.BitMap=v->bm;
        }
    }
    p->hw=pip_hw_possible(p,screen);
    LOCK();
    if (!present_reserve(p->window->WScreen)) {
        UNLOCK();error=PIPERR_NOMEMORY;goto fail;
    }
    p->next=pips;pips=p;pipGen++;
    UNLOCK();
    if(err)*err=0;
    return p->window;
fail:
    if(p) {
        if(p->window)CloseWindow(p->window);
        if(p->source)pbm_free(p->source);
        FreeVec(p);
    }
    if(err)*err=error;
    return NULL;
}
/* ---- video layers (cgxvideo.library): a PIP over a program's own window ---
 * The source bitmap is the caller's; the window stays the caller's too.
 * Indents are the video's distance from the window's inner edges. */
APTR p96_pip_attach(struct Window *w,struct PBitMap *source,UWORD sw,UWORD sh,LONG left,LONG top,LONG right,LONG bottom,LONG keyPen)
{
    struct PrismPIP *p;
    UWORD i;
    if(!w || !source || !w->WScreen || !pbm_get(w->WScreen->RastPort.BitMap)) return NULL;
    if(prism_screen_autoscroll(w->WScreen)) return NULL;     /* not composed (present.c) */
    if(!sw || sw>source->w) sw=source->w;
    if(!sh || sh>source->h) sh=source->h;
    if(!(p=AllocVec(sizeof(*p),MEMF_PUBLIC|MEMF_CLEAR))) return NULL;
    p->window=w;p->source=source;
    /* keyPen -2: the layer has a key, but it is the shared black, which the
     * board would key on everywhere black is drawn: compositor only */
    p->keyPen=keyPen<0 ? -1 : keyPen;
    p->hw=keyPen!=-2 && pip_hw_possible(p,pbm_get(w->WScreen->RastPort.BitMap));
    for(i=0;i<256;i++)p->palette[i]=i*0x010101UL;
    if(!source->rgbTab) source->rgbTab=p->palette;
    p->rel=PIPRel_Width|PIPRel_Height;
    p->left=left;p->top=top;p->width=-(left+right);p->height=-(top+bottom);
    p->clipwidth=sw;p->clipheight=sh;
    LOCK();
    if(!present_reserve(w->WScreen)) { UNLOCK();FreeVec(p);return NULL; }
    p->next=pips;pips=p;pipGen++;
    UNLOCK();
    dbg("pip: attached %lx to window %lx on screen %lx (source %ux%u fmt %u)\n",(ULONG)p,(ULONG)w,
        (ULONG)w->WScreen,source->w,source->h,source->fmt);
    return p;
}
void p96_pip_indent(APTR pip,LONG left,LONG top,LONG right,LONG bottom)
{
    struct PrismPIP *p=pip;
    LOCK();
    p->left=left;p->top=top;p->width=-(left+right);p->height=-(top+bottom);
    pipGen++;
    UNLOCK();
}
/* the window of a video layer closed (Intuition's CloseWindow): its PIP
 * leaves the list; the record stays for p96_pip_detach */
void p96_pip_window_gone(struct Window *w)
{
    struct PrismPIP **link,*p;
    LOCK();
    for(link=&pips;(p=*link);) {
        if(p->window==w) { pip_hw_off(p);*link=p->next;p->window=NULL;p->next=NULL;pipGen++; }
        else link=&p->next;
    }
    UNLOCK();
}
void p96_pip_detach(APTR pip)
{
    struct PrismPIP **link,*p=pip;
    LOCK();
    pip_hw_off(p);
    for(link=&pips;*link && *link!=p;link=&(*link)->next);
    if(*link) { *link=p->next;pipGen++; }
    UNLOCK();
    if(p->source->rgbTab==p->palette) p->source->rgbTab=NULL;
    FreeVec(p);
}

static BOOL P_PIP_Close(struct Window *w __asm("a0"))
{
    struct PrismPIP **link,*p;
    LOCK();
    for(link=&pips;*link && (*link)->window!=w;link=&(*link)->next);
    p=*link;
    if(!p || p->source->locks) { UNLOCK();return FALSE; }
    pip_hw_off(p);
    *link=p->next;pipGen++;
    UNLOCK();
    CloseWindow(w);pbm_free(p->source);FreeVec(p);
    return TRUE;
}
static LONG P_PIP_SetTagList(struct Window *w __asm("a0"),struct TagItem *tags __asm("a1"))
{
    struct PrismPIP *p;LONG n=0;
    LOCK();p=pip_find(w);if(p) { n=pip_set(p,tags);pipGen++; } UNLOCK();
    return n;
}
static LONG P_PIP_GetTagList(struct Window *w __asm("a0"),struct TagItem *tags __asm("a1"))
{
    struct PrismPIP *p;struct TagItem *ti,*next=tags;LONG n=0;
    LOCK_QUIET();p=pip_find(w);
    while(p && (ti=NextTagItem(&next))) {
        ULONG value,*dest=(APTR)ti->ti_Data;
        if(!dest)continue;
        switch(ti->ti_Tag) {
        case P96PIP_SourceFormat:value=pf2rgbf(p->source->fmt);break;
        case P96PIP_SourceBitMap:value=(ULONG)p->source->bm;break;
        case P96PIP_SourceRPort:value=(ULONG)&p->rp;break;
        case P96PIP_SourceWidth:value=p->source->w;break;
        case P96PIP_SourceHeight:value=p->source->h;break;
        case P96PIP_Brightness:value=p->brightness;break;
        case P96PIP_Left:value=p->left;break;
        case P96PIP_Top:value=p->top;break;
        case P96PIP_Width:value=p->width;break;
        case P96PIP_Height:value=p->height;break;
        case P96PIP_Relativity:value=p->rel;break;
        case P96PIP_ClipLeft:value=p->clipleft;break;
        case P96PIP_ClipTop:value=p->cliptop;break;
        case P96PIP_ClipWidth:value=p->clipwidth;break;
        case P96PIP_ClipHeight:value=p->clipheight;break;
        default:continue;
        }
        *dest=value;n++;
    }
    UNLOCK();return n;
}
static struct IntuiMessage *P_PIP_GetIMsg(struct MsgPort *port __asm("a0"))
{ return (struct IntuiMessage *)GetMsg(port); }
static void P_PIP_ReplyIMsg(struct IntuiMessage *msg __asm("a1"))
{ if(msg)ReplyMsg((struct Message *)msg); }

ULONG pipGen;

BOOL p96_pip_rows(struct Screen *s,WORD screenTop,WORD *y0,WORD *y1)
{
    struct PrismPIP *p;
    BOOL any=FALSE;
    for(p=pips;p;p=p->next) {
        struct Window *w=p->window;
        WORD a,b;
        if(w->WScreen!=s || p->hwOn)continue;
        a=w->TopEdge+screenTop;b=a+w->Height;
        if(!any) { *y0=a;*y1=b;any=TRUE; }
        else { if(a<*y0)*y0=a; if(b>*y1)*y1=b; }
    }
    return any;
}
BOOL p96_pip_volatile(struct Screen *s)
{
    struct PrismPIP *p;
    for(p=pips;p;p=p->next)
        if(p->window->WScreen==s && !p->hwOn && (p->source->locks || p->source->direct))return TRUE;
    return FALSE;
}
/* (a layer the board shows itself does not count: no composing for it) */
BOOL p96_pip_active(struct Screen *s)
{
    struct PrismPIP *p;
    for(p=pips;p;p=p->next)if(p->window->WScreen==s && !p->hwOn)return TRUE;
    return FALSE;
}
static ULONG pip_bright(ULONG rgb,LONG change)
{
    UBYTE result[3];UWORD i;
    for(i=0;i<3;i++) {
        LONG v=((rgb>>(16-8*i))&255)+change;
        result[i]=v<0 ? 0 : v>255 ? 255 : v;
    }
    return ((ULONG)result[0]<<16)|((ULONG)result[1]<<8)|result[2];
}
/* Layer locks are attempted, never waited on while holding the board lock. */
void p96_pip_compose(struct PBitMap *dst,struct Screen *screen,WORD screenTop,WORD skipY0,WORD skipY1)
{
    struct PrismPIP *p;
    struct PBitMap *base=pbm_get(screen->RastPort.BitMap);
    for(p=pips;p;p=p->next) {
        struct Window *w=p->window;
        struct ClipRect *cr;
        LONG iw,ih,left,top,width,height,x,y,cw,ch;
        ULONG lastRGB=~0UL;
        UBYTE lastPixel[4];
        if(w->WScreen!=screen || p->hwOn || !w->WLayer || !AttemptSemaphore(&w->WLayer->Lock))continue;
        iw=w->Width-w->BorderLeft-w->BorderRight;ih=w->Height-w->BorderTop-w->BorderBottom;
        left=w->LeftEdge+w->BorderLeft+p->left+((p->rel&PIPRel_Right)?iw:0);
        top=w->TopEdge+w->BorderTop+p->top+((p->rel&PIPRel_Bottom)?ih:0);
        width=p->width+((p->rel&PIPRel_Width)?iw:0);
        height=p->height+((p->rel&PIPRel_Height)?ih:0);
        cw=p->clipwidth;ch=p->clipheight;
        if(width<=0 || height<=0 || width>32767 || height>32767 || cw<=0 || ch<=0 ||
           p->clipleft<0 || p->cliptop<0 || cw>p->source->w-p->clipleft || ch>p->source->h-p->cliptop)
            goto unlock;
        for(cr=w->WLayer->ClipRect;cr;cr=cr->Next) {
            LONG x0=left,y0=top,x1=left+width,y1=top+height;
            if(cr->obscured)continue;
            if(x0<w->LeftEdge+w->BorderLeft)x0=w->LeftEdge+w->BorderLeft;
            if(y0<w->TopEdge+w->BorderTop)y0=w->TopEdge+w->BorderTop;
            if(x1>w->LeftEdge+w->Width-w->BorderRight)x1=w->LeftEdge+w->Width-w->BorderRight;
            if(y1>w->TopEdge+w->Height-w->BorderBottom)y1=w->TopEdge+w->Height-w->BorderBottom;
            if(x0<cr->bounds.MinX)x0=cr->bounds.MinX;
            if(y0<cr->bounds.MinY)y0=cr->bounds.MinY;
            if(x1>cr->bounds.MaxX+1)x1=cr->bounds.MaxX+1;
            if(y1>cr->bounds.MaxY+1)y1=cr->bounds.MaxY+1;
            if(x0<0)x0=0;
            if(y0+screenTop<0)y0=-screenTop;
            if(x1>dst->w)x1=dst->w;
            if(y1+screenTop>dst->h)y1=dst->h-screenTop;
            for(y=y0;y<y1;y++) {
              if(y+screenTop>=skipY0 && y+screenTop<skipY1)continue;   /* under the front screen */
              for(x=x0;x<x1;x++) {
                LONG sx=p->clipleft+(x-left)*cw/width,sy=p->cliptop+(y-top)*ch/height;
                const UBYTE *src=p->source->pix+sy*p->source->bpr+sx*p->source->bpp;
                UBYTE *d=dst->pix+(y+screenTop)*dst->bpr+x*dst->bpp;
                struct PBitMap *colours=p->source;
                if(p->source->fmt==PF_CLUT8 && base && base->fmt==PF_CLUT8)
                    colours=base;
                if(colours->fmt==PF_CLUT8 && dst->fmt==PF_CLUT8 &&
                   colours->rgbTab==dst->rgbTab && !p->brightness)*d=*src;
                else {
                    ULONG rgb=pip_bright(composite_rgb(colours,src),p->brightness);
                    UBYTE k;
                    /* Scaled pixels and flat runs share their quantization. */
                    if(rgb!=lastRGB) { composite_put(dst,lastPixel,rgb);lastRGB=rgb; }
                    for(k=0;k<dst->bpp;k++)d[k]=lastPixel[k];
                }
            }}
        }
unlock:
        ReleaseSemaphore(&w->WLayer->Lock);
    }
}

/* ---- the system and the board --------------------------------------- */


static LONG P_GetRTGDataTagList(struct TagItem *tags __asm("a0"))
{
    struct TagItem *ti, *tl = tags;
    LONG n = 0;
    while ((ti = NextTagItem(&tl)))
        if (ti->ti_Tag == P96RD_NumberOfBoards && ti->ti_Data) {
            *(ULONG *)ti->ti_Data = prism_ncards();
            n++;
        }
    return n;
}

static LONG P_GetBoardDataTagList(ULONG boardNo __asm("d0"), struct TagItem *tags __asm("a0"))
{
    struct TagItem *ti, *tl = tags;
    ULONG freeBytes, largest, i, formats = 0;
    LONG n = 0;

    struct PrismCard *c;
    if (boardNo >= prism_ncards())
        return 0;
    c = &cards[boardNo];
    LOCK_QUIET();
    freeBytes = vram_free_bytes(c, &largest);
    UNLOCK();
    for (i = 1; i < RGBFB_MaxFormats; i++)
        if (rgbf2pf[i] != PF_COUNT && (c->b->formats & PF_BIT(rgbf2pf[i])))
            formats |= RGBFF(i);
    while ((ti = NextTagItem(&tl))) {
        ULONG *v = (ULONG *)ti->ti_Data;
        if (!v)
            continue;
        n++;
        switch (ti->ti_Tag) {
        case P96BD_BoardName:
        case P96BD_ChipName:          *v = (ULONG)c->b->name; break;
        case P96BD_TotalMemory:       *v = c->b->vramSize; break;
        case P96BD_FreeMemory:        *v = freeBytes; break;
        case P96BD_LargestFreeMemory: *v = largest; break;
        case P96BD_MonitorSwitch:     *v = TRUE; break;
        case P96BD_RGBFormats:        *v = formats; break;
        case P96BD_MemoryClock:       *v = 0; break;
        default:                      n--;
        }
    }
    return n;
}

/* ---- the library ---------------------------------------------------- */

static const APTR funcs[] = {
    (APTR)L_Open, (APTR)L_Close, (APTR)L_Expunge, (APTR)L_Null,
    (APTR)P_AllocBitMap,               /*  -30 */
    (APTR)P_FreeBitMap,
    (APTR)P_GetBitMapAttr,
    (APTR)P_LockBitMap,
    (APTR)P_UnlockBitMap,
    (APTR)P_BestModeIDTagList,         /*  -60 */
    (APTR)P_RequestModeIDTagList,
    (APTR)P_AllocModeListTagList,
    (APTR)P_FreeModeList,
    (APTR)P_GetModeIDAttr,
    (APTR)P_OpenScreenTagList,         /*  -90 */
    (APTR)P_CloseScreen,
    (APTR)P_WritePixelArray,
    (APTR)P_ReadPixelArray,
    (APTR)P_WritePixel,
    (APTR)P_ReadPixel,                 /* -120 */
    (APTR)P_RectFill,
    (APTR)P_WriteTrueColorData,
    (APTR)P_ReadTrueColorData,
    (APTR)P_PIP_OpenTagList,
    (APTR)P_PIP_Close,
    (APTR)P_PIP_SetTagList,
    (APTR)P_PIP_GetTagList,
    (APTR)P_PIP_GetIMsg,
    (APTR)P_PIP_ReplyIMsg,
    (APTR)P_GetRTGDataTagList,         /* -180 */
    (APTR)P_GetBoardDataTagList,
    (APTR)P_EncodeColor,
    (APTR)-1
};

BOOL p96_init(void)
{
    struct Library *lib;

    Forbid();
    lib = (struct Library *)FindName(&SysBase->LibList, libName);
    Permit();
    if (lib) {
        dbg("p96: a Picasso96API.library is already running - not adding ours\n");
        return FALSE;
    }
    if (!(p96Base = MakeLibrary((APTR)funcs, NULL, NULL, sizeof(struct Library), 0)))
        return FALSE;
    p96Base->lib_Node.ln_Type = NT_LIBRARY;
    p96Base->lib_Node.ln_Name = libName;
    p96Base->lib_Flags = LIBF_SUMUSED | LIBF_CHANGED;
    p96Base->lib_Version = 2;
    p96Base->lib_Revision = 500;
    p96Base->lib_IdString = libId;
    AddLibrary(p96Base);
    return TRUE;
}

BOOL p96_remove(void)
{
    if (!p96Base)
        return TRUE;
    Forbid();
    if (p96Base->lib_OpenCnt || pips) {
        Permit();
        return FALSE;
    }
    Remove(&p96Base->lib_Node);
    Permit();
    FreeMem((UBYTE *)p96Base - p96Base->lib_NegSize, p96Base->lib_NegSize + p96Base->lib_PosSize);
    p96Base = NULL;
    return TRUE;
}
