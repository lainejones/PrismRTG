/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Stefan Reinauer */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "boardops.h"
static ULONG calls;
static enum PrismResult result;
static enum PrismResult mock_fill(struct PrismBoard *b,const struct PrismSurface *s,
    UWORD x,UWORD y,UWORD w,UWORD h,ULONG colour)
{
    (void)b;(void)x;(void)y;(void)w;(void)h;(void)colour;
    assert(s->format==PF_RGB565BE);calls++;return result;
}
static enum PrismResult mock_copy(struct PrismBoard *b,const struct PrismSurface *s,
    const struct PrismSurface *d,UWORD sx,UWORD sy,UWORD dx,UWORD dy,UWORD w,UWORD h)
{
    (void)b;(void)sx;(void)sy;(void)dx;(void)dy;(void)w;(void)h;
    assert(s->pitch==128 && d->pitch==256);calls++;return result;
}
static enum PrismResult mock_ellipse(struct PrismBoard *b,const struct PrismSurface *s,
    WORD cx,WORD cy,UWORD a,UWORD bb,UWORD x0,UWORD y0,UWORD x1,UWORD y1,ULONG colour)
{
    (void)b;(void)s;(void)colour;
    assert(cx==-5 && cy==20 && a==20 && bb==10 && x0==0 && y0==10 && x1==15 && y1==15);
    calls++;return result;
}
static const UWORD pat4[4]={0x5555,0xaaaa,0xff00,0x00ff};
static enum PrismResult mock_pattern(struct PrismBoard *b,const struct PrismSurface *s,
    UWORD x,UWORD y,UWORD w,UWORD h,const UWORD *rows,UWORD nrows,UWORD xoff,UWORD yoff,
    ULONG fg,ULONG bg,BOOL tr)
{
    (void)b;(void)s;
    assert(x==8 && y==4 && w==16 && h==12 && rows==pat4 && nrows==4 && xoff==3 && yoff==2 &&
           fg==0x1234 && bg==0x5678 && tr);
    calls++;return result;
}
int main(void)
{
    struct PrismOps ops={.fill=mock_fill,.copy=mock_copy,.ellipse=mock_ellipse,.pattern=mock_pattern};
    struct PrismBoard b;
    struct PrismSurface s={NULL,0,2048,128,64,16,PF_RGB565BE,2,PSF_VRAM},d=s;
    memset(&b,0,sizeof(b));b.ops=&ops;
    result=PR_DECLINED;
    assert(board_fill(&b,&s,0,0,32,16,0)==PR_DECLINED && calls==1);
    result=PR_DONE;
    assert(board_fill(&b,&s,0,0,32,16,0)==PR_DONE && calls==2);
    assert(board_fill(&b,&s,63,0,2,1,0)==PR_DECLINED && calls==2);
    assert(board_fill(&b,&s,0,0,0,1,0)==PR_DECLINED && calls==2);
    d.pitch=256;d.allocation=4096;d.offset=2048;
    assert(board_copy(&b,&s,&d,0,0,0,0,64,16)==PR_DONE && calls==3);
    d.format=PF_RGB565LE;
    assert(board_copy(&b,&s,&d,0,0,0,0,64,16)==PR_DECLINED && calls==3);
    d=s;d.bpp=1;
    assert(board_fill(&b,&d,0,0,1,1,0)==PR_DECLINED && calls==3);
    d=s;d.allocation=1;
    assert(board_line(&b,&d,0,0,1,1,0)==PR_DECLINED);
    assert(board_line(&b,NULL,0,0,1,1,0)==PR_DECLINED);
    /* ellipse: a driver whose table predates it is never called; the clip
     * rectangle must lie in the surface, the centre need not */
    assert(board_ellipse(&b,&s,-5,20,20,10,0,10,15,15,0)==PR_DECLINED && calls==3);
    b.opsSize=sizeof(ops);
    assert(board_ellipse(&b,&s,-5,20,20,10,0,10,15,15,0)==PR_DONE && calls==4);
    assert(board_ellipse(&b,&s,-5,20,20,10,0,10,15,16,0)==PR_DECLINED && calls==4);
    assert(board_ellipse(&b,&s,-5,20,20,10,15,10,0,15,0)==PR_DECLINED && calls==4);
    /* pattern: called only with a whole rectangle in the surface and a
     * pattern of 1 to 256 rows, a power of two, its first bit and row in it */
    assert(board_pattern(&b,&s,8,4,16,12,pat4,4,3,2,0x1234,0x5678,TRUE)==PR_DONE && calls==5);
    assert(board_pattern(&b,&s,8,4,16,61,pat4,4,3,2,0x1234,0x5678,TRUE)==PR_DECLINED);
    assert(board_pattern(&b,&s,8,4,16,12,NULL,4,3,2,0x1234,0x5678,TRUE)==PR_DECLINED);
    assert(board_pattern(&b,&s,8,4,16,12,pat4,3,3,2,0x1234,0x5678,TRUE)==PR_DECLINED);
    assert(board_pattern(&b,&s,8,4,16,12,pat4,0,0,0,0x1234,0x5678,TRUE)==PR_DECLINED);
    assert(board_pattern(&b,&s,8,4,16,12,pat4,512,3,2,0x1234,0x5678,TRUE)==PR_DECLINED);
    assert(board_pattern(&b,&s,8,4,16,12,pat4,4,16,2,0x1234,0x5678,TRUE)==PR_DECLINED);
    assert(board_pattern(&b,&s,8,4,16,12,pat4,4,3,4,0x1234,0x5678,TRUE)==PR_DECLINED && calls==5);
    b.opsSize=offsetof(struct PrismOps,pattern);
    assert(board_pattern(&b,&s,8,4,16,12,pat4,4,3,2,0x1234,0x5678,TRUE)==PR_DECLINED && calls==5);
    b.opsSize=0;calls=3;
    result=PR_RETRY;
    assert(board_fill(&b,&s,0,0,32,16,0)==PR_RETRY && calls==4);
    assert(b.faults==1 && !(b.flags & PBF_ACCEL_BROKEN));
    result=PR_DONE;
    assert(board_fill(&b,&s,0,0,32,16,0)==PR_DONE && calls==5);
    result=PR_FAILED;
    assert(board_fill(&b,&s,0,0,32,16,0)==PR_FAILED && calls==6);
    assert(b.faults==2 && (b.flags & PBF_ACCEL_BROKEN));
    assert(board_fill(&b,&s,0,0,32,16,0)==PR_DECLINED && calls==6);
    puts("board operation contracts passed");
    return 0;
}
