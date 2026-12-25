/* SPDX-License-Identifier: GPL-3.0-only */
/* A video layer on the board's overlay while its screen moves (p96.c): what
 * the board is asked, on one without setBands and on one with it. */
#include <assert.h>
#include <stdio.h>
#include "../src/p96.c"

struct PrismBoard board;
struct PrismCard cards[MAX_CARDS];
struct SignalSemaphore lock;
struct GfxBase *GfxBase=NULL; /* not common: keeps libnix from auto-opening it */
struct PBitMap *pbmTable[PBM_MAX];
volatile ULONG prismActivity,pixelGen,paletteGen;
struct PBitMap *swOn;
volatile UBYTE swBack;
void sw_hit(void) {}
void sw_back(void) {}
UBYTE pen_nearest(const ULONG *tab,ULONG c) { (void)tab;(void)c;return 0; }

/* three screens, front to back; the layers' windows on any of them */
static struct Screen screens[3];
static struct PBitMap bitmaps[3];
static struct Window windows[2];
static struct Layer layers[2];
static struct ClipRect clips[2];
static struct PBitMap video[2];
static struct PrismPIP layer[2];
static BOOL dragging=TRUE,refuse;

static struct PrismOverlay shown;
static BOOL isShown;
static ULONG sets,offs;

BOOL prism_dragging(void) { return dragging; }
BOOL prism_hw_overlay(void) { return TRUE; }
BOOL pbm_is_shown(struct PBitMap *p) { return p==&bitmaps[0]; }
struct Screen *prism_back_screen(struct PrismCard *c,struct Screen *s) { (void)c;return s ? s->NextScreen : NULL; }
struct PBitMap *prism_screen_bitmap(struct PrismCard *c,struct Screen *s) { (void)c;return &bitmaps[s-screens]; }
struct Screen *prism_display_layers(struct PrismCard *c,struct PBitMap **f,struct PBitMap **b,
    WORD *top,WORD *backTop,UWORD *w,UWORD *h)
{ (void)c;*f=&bitmaps[0];*b=&bitmaps[1];*top=screens[0].TopEdge;*backTop=screens[1].TopEdge;*w=1920;*h=1080;return screens; }

static BOOL overlay_set(struct PrismBoard *b,const struct PrismOverlay *o)
{ (void)b;sets++;if(refuse)return FALSE;shown=*o;isShown=TRUE;return TRUE; }
static void overlay_off(struct PrismBoard *b) { (void)b;offs++;isShown=FALSE; }
static BOOL set_bands(struct PrismBoard *b,const struct PrismBand *bands,UWORD n) { (void)b;(void)bands;(void)n;return TRUE; }

/* the main loop's two calls, without what lies between */
static void tick(void) { p96_pip_hw_tick(TRUE);p96_pip_hw_tick(FALSE); }

/* the first layer as the board has it: rows of its source, lines of the display */
static BOOL is(ULONG row,ULONG rows,LONG y,LONG lines)
{
    return isShown && layer[0].hwOn && shown.srcOff==4096+row*1280 && shown.srcH==rows &&
        shown.srcW==640 && shown.srcPitch==1280 && shown.dstX==100 && shown.dstW==1280 &&
        shown.dstY==y && shown.dstH==lines;
}

static void setup(void)
{
    static struct BitMap bm[3];
    UWORD i;
    InitSemaphore(&lock);
    board.overlaySet=overlay_set;board.overlayOff=overlay_off;
    cards[0].b=&board;
    for(i=0;i<3;i++) {
        screens[i].Width=1920;screens[i].Height=1080;
        screens[i].NextScreen=i<2 ? &screens[i+1] : NULL;
        screens[i].RastPort.BitMap=&bm[i];
        bm[i].Flags=BMF_PRISM;bm[i].pad=PBM_PAD_MAGIC|i;
        pbmTable[i]=&bitmaps[i];bitmaps[i].dummy=&bm[i];
        bitmaps[i].card=&cards[0];bitmaps[i].bd=&board;bitmaps[i].bpp=4;bitmaps[i].fmt=PF_BGRA32;
        bitmaps[i].w=1920;bitmaps[i].h=1080;bitmaps[i].bpr=7680;bitmaps[i].inVram=TRUE;
    }
    for(i=0;i<2;i++) {
        InitSemaphore(&layers[i].Lock);
        layers[i].ClipRect=&clips[i];
        windows[i].WScreen=&screens[0];windows[i].WLayer=&layers[i];
        windows[i].LeftEdge=100;windows[i].TopEdge=300;windows[i].Width=1280;windows[i].Height=720;
        video[i].card=&cards[0];video[i].bd=&board;video[i].fmt=PF_YUV_CGX;video[i].bpp=2;
        video[i].w=640;video[i].h=360;video[i].bpr=1280;video[i].inVram=TRUE;
        video[i].vramOff=4096+i*0x100000UL;
        layer[i].window=&windows[i];layer[i].source=&video[i];
        layer[i].rel=PIPRel_Width|PIPRel_Height;layer[i].clipwidth=640;layer[i].clipheight=360;
        layer[i].keyPen=-1;layer[i].hw=1;
    }
    pips=&layer[0];
}

/* No setBands: whole on the front screen, or not at all. */
static void without_bands(void)
{
    ULONG n;
    tick();assert(sets==1 && is(0,360,300,720));
    tick();assert(sets==1);                              /* nothing moved */
    screens[0].TopEdge=60;tick();assert(is(0,360,360,720));
    screens[0].TopEdge=61;tick();assert(!isShown && !layer[0].hwOn && offs==1);
    assert(p96_pip_active(&screens[0]));                 /* composed */
    screens[0].TopEdge=0;tick();assert(is(0,360,300,720));
    windows[0].WScreen=&screens[1];tick();assert(!isShown && !layer[0].hwOn);
    n=sets;screens[0].TopEdge=1000;tick();assert(!isShown && sets==n && p96_pip_active(&screens[1]));
    screens[0].TopEdge=0;windows[0].WScreen=&screens[0];tick();assert(isShown);
    clips[0].obscured=1;tick();assert(!isShown);clips[0].obscured=0;
    pip_hw_off(&layer[0]);
}

static void with_bands(void)
{
    ULONG n;
    board.setBands=set_bands;
    p96_pip_hw_tick(FALSE);assert(!isShown);             /* the other boards' turn */
    tick();assert(is(0,360,300,720));
    /* the front one goes down: cut at the bottom, then out of sight */
    screens[0].TopEdge=60;tick();assert(is(0,360,360,720));
    screens[0].TopEdge=61;n=offs;tick();assert(is(0,359,361,719));
    screens[0].TopEdge=460;tick();assert(is(0,160,760,320));
    screens[0].TopEdge=748;tick();assert(is(0,16,1048,32) && offs==n);
    screens[0].TopEdge=749;tick();
    assert(!isShown && offs==n+1 && layer[0].hwOn && !p96_pip_active(&screens[0]));
    tick();screens[0].TopEdge=1079;tick();assert(offs==n+1 && !p96_pip_active(&screens[0]));
    screens[0].TopEdge=460;tick();assert(is(0,160,760,320));
    /* without dragging the display shows it at the top */
    dragging=FALSE;tick();assert(is(0,360,300,720));dragging=TRUE;
    /* behind the front one: from its own top to the front's */
    windows[0].WScreen=&screens[1];screens[0].TopEdge=0;tick();
    assert(!isShown && !layer[0].hwOn);                  /* not on display at all */
    screens[0].TopEdge=200;tick();assert(!isShown && layer[0].hwOn && !p96_pip_active(&screens[1]));
    screens[0].TopEdge=660;tick();assert(is(0,180,300,360));
    screens[0].TopEdge=1050;tick();assert(is(0,360,300,720));
    screens[1].TopEdge=500;tick();assert(is(0,125,800,250));
    screens[1].TopEdge=1050;tick();assert(!isShown && !layer[0].hwOn);
    screens[1].TopEdge=-400;tick();assert(is(50,310,0,620));     /* scrolled up */
    screens[1].TopEdge=0;
    /* the third one, under both */
    windows[0].WScreen=&screens[2];screens[1].TopEdge=660;tick();assert(is(0,180,300,360));
    screens[1].Width=640;tick();assert(is(0,180,300,360));       /* that one shows as black */
    screens[1].Width=1920;screens[1].TopEdge=0;windows[0].WScreen=&screens[1];
    /* of another size: black, so no video on it */
    screens[1].Height=540;tick();assert(!isShown && !layer[0].hwOn);screens[1].Height=1080;
    dragging=FALSE;tick();assert(!isShown);dragging=TRUE;tick();assert(isShown);
    /* a colour key counts on the front screen only */
    layer[0].keyPen=1;tick();assert(!isShown && !layer[0].hwOn);
    windows[0].WScreen=&screens[0];screens[0].TopEdge=460;tick();
    assert(is(0,160,760,320) && shown.keyed);layer[0].keyPen=-1;
    /* covered: composed, dragged or not */
    clips[0].obscured=1;tick();assert(!isShown && p96_pip_active(&screens[0]));
    clips[0].obscured=0;tick();assert(isShown);
    /* a second layer: composed while the first is seen, on the board when it
     * is not, and the first is composed if it comes back into sight */
    layer[0].next=&layer[1];windows[1].TopEdge=0;tick();
    assert(is(0,160,760,320) && !layer[1].hwOn);
    screens[0].TopEdge=800;tick();
    assert(isShown && layer[0].hwOn && layer[1].hwOn && shown.srcOff==4096+0x100000UL);
    screens[0].TopEdge=460;tick();
    assert(isShown && !layer[0].hwOn && layer[1].hwOn && shown.dstY==460);
    pip_hw_off(&layer[1]);layer[0].next=NULL;
    /* refused: composed, and asked again a second later */
    refuse=TRUE;tick();n=sets;assert(!layer[0].hwOn && p96_pip_active(&screens[0]));
    refuse=FALSE;tick();assert(sets==n && !isShown);
    for(n=0;n<50;n++)tick();
    assert(is(0,160,760,320));
}

int main(void)
{
    setup();
    without_bands();
    with_bands();
    puts("pip_overlay: whole or not without bands; cut, behind, hidden, keyed, two layers with them passed");
    return 0;
}
