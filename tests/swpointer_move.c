/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * swpointer_move.c - pointer.c: the software pointer moving in the shown
 * bitmap. Every copy into the picture is watched: the pointer must stay on
 * screen while it moves (taking it out and drawing it again left the
 * picture without a pointer for a moment - it flickered on a Picasso II,
 * LIV2 2026-12-09), and after each move the picture must be the background
 * with exactly one pointer on it (the save-under right, overlapping and
 * far moves, edges).
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <proto/exec.h>

static void watch_copy(const void *s, void *d, unsigned long n);
#undef CopyMem
#define CopyMem(s, d, n) watch_copy((s), (d), (n))
#include "../src/pointer.c"

struct PrismBoard board;
struct PrismCard cards[MAX_CARDS] = { { &board, 0, 0 } };
struct SignalSemaphore lock;
volatile ULONG pixelGen;
volatile ULONG paletteGen;                /* render.c: CLUT pointers only */
UBYTE pen_nearest(const ULONG *tab, ULONG c) { (void)tab; (void)c; return 1; }
struct GfxBase *GfxBase = NULL;
BOOL present_ready(struct PrismCard *c) { (void)c; return FALSE; }
void present_stop(struct PrismCard *c) { (void)c; }
void present_invalidate(struct PrismCard *c) { (void)c; }
BOOL prism_dragging(void) { return FALSE; }
BOOL prism_display_scroll(struct PrismCard *c, WORD *rx, WORD *ry) { (void)c; *rx = *ry = 0; return FALSE; }
BOOL prism_autoscroll(struct PrismCard *c, WORD mx, WORD my) { (void)c; (void)mx; (void)my; return FALSE; }
WORD prism_span_origin(const struct PrismCard *c) { (void)c; return -1; }
struct PrismCard *prism_span_card(WORD x, WORD *ox) { (void)x; *ox = 0; return NULL; }
BOOL prism_software_pointer(void) { return TRUE; }
UBYTE prism_ncards(void) { return 1; }
struct Screen *prism_display_layers(struct PrismCard *c, struct PBitMap **f, struct PBitMap **b,
    WORD *top, WORD *bt, UWORD *w, UWORD *h)
{ (void)c; (void)f; (void)b; (void)bt; (void)w; (void)h; *top = 0; return NULL; }

#define W 160
#define H 120
#define BPP 3
#define PTR 0x112233UL                  /* the pointer's only colour (pen 1) */
static UBYTE video[W * H * BPP], expect[W * H * BPP];
static struct PBitMap shown;
struct PBitMap *prism_display_bitmap(struct PrismCard *c) { (void)c; return &shown; }

static ULONG area;                       /* pointer pixels on the picture when whole */
static ULONG fewest;                     /* fewest seen after any copy during a move */
static BOOL watching;

static ULONG count_pointer(void)
{
    ULONG i, n = 0;
    for (i = 0; i < W * H; i++)
        if (video[i * 3] == 0x11 && video[i * 3 + 1] == 0x22 && video[i * 3 + 2] == 0x33)
            n++;
    return n;
}

static void watch_copy(const void *s, void *d, unsigned long n)
{
    memmove(d, s, n);
    if (watching && (UBYTE *)d >= video && (UBYTE *)d < video + sizeof(video)) {
        ULONG c = count_pointer();
        if (c < fewest)
            fewest = c;
    }
}

/* the background: a pattern no pointer pixel equals */
static void paint(void)
{
    ULONG i;
    for (i = 0; i < W * H; i++) {
        video[i * 3] = (UBYTE)(i * 7);
        video[i * 3 + 1] = (UBYTE)(i >> 3);
        video[i * 3 + 2] = 0x80 | (UBYTE)i;
    }
    memcpy(expect, video, sizeof(video));
}

/* the picture must be the background with the pointer drawn at x,y */
static void check(WORD x, WORD y)
{
    WORD r, c;
    for (r = 0; r < H; r++)
        for (c = 0; c < W; c++) {
            const UBYTE *v = video + ((ULONG)r * W + c) * 3, *e = expect + ((ULONG)r * W + c) * 3;
            BOOL in = c >= x && c < x + imgW && r >= y && r < y + imgH &&
                      image[(r - y) * CURSOR_SIZE + (c - x)];
            if (in)
                assert(v[0] == 0x11 && v[1] == 0x22 && v[2] == 0x33);
            else
                assert(!memcmp(v, e, 3));
        }
}

static void move_to(WORD x, WORD y, BOOL whole)
{
    posX = x;
    posY = y;
    fewest = ~0UL;
    watching = TRUE;
    pointer_tick();
    watching = FALSE;
    check(x, y);
    if (whole)
        assert(fewest >= area);         /* never a picture without the whole pointer */
}

int main(void)
{
    static const WORD path[][2] = {
        { 20, 20 }, { 23, 21 }, { 30, 26 }, { 24, 30 }, { 18, 18 },   /* small, overlapping */
        { 90, 70 }, { 10, 80 }, { 120, 15 },                            /* far: no overlap */
        { 100, 101 }, { 104, 103 }, { 70, 60 }
    };
    WORD r, c, i;
    shown.pix = video; shown.bpr = W * BPP; shown.w = W; shown.h = H;
    shown.bpp = BPP; shown.fmt = PF_RGB24; shown.bd = &board; shown.card = &cards[0];
    board.flags = 0;                     /* no hardware cursor */
    /* an arrow, 11 wide and 16 high, all pen 1 */
    memset(image, 0, sizeof(image));
    for (r = 0; r < 16; r++)
        for (c = 0; c <= r && c < 11; c++)
            image[r * CURSOR_SIZE + c] = 1;
    imgW = 11; imgH = 16;
    for (area = 0, r = 0; r < 16; r++)
        for (c = 0; c < 11; c++)
            area += image[r * CURSOR_SIZE + c] != 0;
    colours[0] = 0x11; colours[1] = 0x22; colours[2] = 0x33;
    haveImage = TRUE;
    paint();
    pointer_on(NULL, &cards[0]);
    posX = 5; posY = 5;
    pointer_tick();
    check(5, 5);
    for (i = 0; i < (WORD)(sizeof(path) / sizeof(path[0])); i++)
        move_to(path[i][0], path[i][1], TRUE);
    /* to an edge (part of the pointer off the picture) and back */
    move_to(W - 4, H - 3, FALSE);
    move_to(40, 40, FALSE);
    assert(count_pointer() == area);
    pointer_off();
    assert(!memcmp(video, expect, sizeof(video)));
    puts("Software pointer moves without leaving the picture passed");
    return 0;
}
