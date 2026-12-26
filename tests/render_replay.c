/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Stefan Reinauer
 * Copyright (C) 2026 Laine Jones */
#include <assert.h>
#include <stdio.h>
#include "../src/render.c"
struct PrismBoard board;
struct SignalSemaphore lock;
struct GfxBase *GfxBase=NULL; /* not common: keeps libnix from auto-opening it */
struct PrismCard cards[MAX_CARDS] = { { &board, 0, 0 } }; /* textBad 0: no depth failed */
static ULONG hw_calls,hw_fill_colour,hw_line_colour,hw_expand_fg,hw_expand_bg;
static enum PrismResult outcome=PR_FAILED;
void dbg(const char *fmt,...) { (void)fmt; } /* PrismD's debug log */
enum PrismResult pbm_hw_fill(struct PBitMap *p,UBYTE b,UWORD x,UWORD y,UWORD w,UWORD h,ULONG c)
{ (void)w;(void)h;p->pix[y*p->bpr+x*p->bpp]=0xee;hw_calls++;if(b==3)hw_fill_colour=c;return outcome; }
enum PrismResult pbm_hw_copy(struct PBitMap *s,struct PBitMap *d,UWORD sx,UWORD sy,UWORD dx,UWORD dy,UWORD w,UWORD h)
{ (void)s;(void)sx;(void)sy;(void)w;(void)h;if(outcome==PR_DECLINED)return outcome;d->pix[dy*d->bpr+dx*d->bpp]=0xee;hw_calls++;return outcome; }
/* no card here: render.c inverts by itself */
BOOL pbm_invert(struct PBitMap *p,WORD x,WORD y,WORD w,WORD h)
{ return FALSE; }
enum PrismResult pbm_hw_rop(struct PBitMap *s,struct PBitMap *d,UWORD sx,UWORD sy,UWORD dx,UWORD dy,UWORD w,UWORD h,UBYTE mt)
{ (void)s;(void)d;(void)sx;(void)sy;(void)dx;(void)dy;(void)w;(void)h;(void)mt;return PR_DECLINED; } /* the CPU path is what this test replays */
enum PrismResult pbm_hw_line(struct PBitMap *p,WORD x,WORD y,WORD dx,WORD dy,ULONG c)
{ (void)dx;(void)dy;p->pix[y*p->bpr+x*p->bpp]=0xee;hw_calls++;if(p->bpp==3)hw_line_colour=c;return outcome; }
enum PrismResult pbm_hw_expand(struct PBitMap *p,UWORD x,UWORD y,UWORD w,UWORD h,const UBYTE *src,ULONG mod,ULONG fg,ULONG bg,BOOL tr)
{ (void)w;(void)h;(void)src;(void)mod;(void)tr;p->pix[y*p->bpr+x*p->bpp]=0xee;hw_calls++;if(p->bpp==3){hw_expand_fg=fg;hw_expand_bg=bg;}return outcome; }
enum PrismResult pbm_hw_planar(const struct PrismPlanar *s,struct PBitMap *p,UWORD sx,UWORD sy,UWORD dx,UWORD dy,UWORD w,UWORD h,UBYTE mt,UBYTE mask)
{ (void)s;(void)p;(void)sx;(void)sy;(void)dx;(void)dy;(void)w;(void)h;(void)mt;(void)mask;return PR_DECLINED; }
enum PrismResult pbm_hw_planar_mask(const struct PrismPlanar *s,struct PBitMap *p,UWORD sx,UWORD sy,UWORD dx,UWORD dy,UWORD w,UWORD h,UBYTE mask,const UBYTE *m,ULONG mb)
{ (void)s;(void)p;(void)sx;(void)sy;(void)dx;(void)dy;(void)w;(void)h;(void)mask;(void)m;(void)mb;return PR_DECLINED; }
/* A copy inside one bitmap in VRAM, without a blitter: to either side, in every
 * pixel size, against memmove; the bytes around stay. Closer than NEAR_BYTES a
 * row goes through rgbRow, further away or in fast RAM not. */
static void sideways(void)
{
    enum { W=90,H=3,X=70 };
    static const WORD dist[]={0,1,2,3,4,5,7,8,9,15,16,17,21,22,31,32,33,63,64,65,X},widths[]={1,2,3,7,W};
    static const UBYTE fmts[]={0,PF_CLUT8,PF_RGB565BE,PF_BGR24,PF_ARGB32};
    static UBYTE pix[H*(X*2+W)*4+8],want[sizeof(pix)];
    static struct PrismBoard plain;
    struct PBitMap p={0};
    UWORD bpp,k,n,y;ULONG i,odd,ram;
    outcome=PR_DECLINED;
    for(ram=0;ram<2;ram++) for(bpp=1;bpp<=4;bpp++) for(odd=0;odd<2;odd++) for(k=0;k<5;k++) for(n=0;n<42;n++) {
        WORD w=widths[k],dx=n&1 ? -dist[n>>1] : dist[n>>1];
        ULONG bpr=(X*2+W)*bpp;LONG shift=(LONG)dx*bpp;
        struct Surf s={pix+odd,bpr,bpp,NULL,NULL,fmts[bpp],NULL,X*2+W,H,&p};
        BOOL near=!ram && shift>-NEAR_BYTES && shift<NEAR_BYTES;
        p.card=&cards[0];p.bd=&plain;p.pix=pix+odd;p.w=s.w;p.h=H;p.bpr=bpr;p.bpp=bpp;p.fmt=fmts[bpp];p.inVram=!ram;
        for(i=0;i<sizeof(pix);i++) pix[i]=want[i]=(UBYTE)(i*7+(i>>8));
        for(y=0;y<H;y++) memmove(want+odd+y*bpr+(X+dx)*bpp,want+odd+y*bpr+X*bpp,(ULONG)w*bpp);
        memset(rgbRow,0xa5,16);
        blit(&s,X,0,&s,X+dx,0,w,H,0xc0,255);
        assert(!memcmp(pix,want,sizeof(pix)));
        if((ULONG)w*bpp>=8) assert((rgbRow[1]!=0xa5a5a5a5)==near);
    }
}

int main(void)
{
    UBYTE pixels[64*8*4],bits[8]={0x80,0x80,0x80,0x80,0x80,0x80,0x80,0x80};
    struct PBitMap p={0};struct RastPort rp={0};
    struct LineCtx line={&rp,0,0,63,0,0xffff};
    struct TmplCtx text={&rp,bits,0,1,0,0};
    struct PrismOps ops={0};ULONG i,before;
    /* The mocks replace hardware submission after the same render guards. */
    ops.fill=(void *)1;ops.copy=(void *)1;ops.line=(void *)1;ops.expand=(void *)1;
    board.ops=&ops;board.opsSize=sizeof(ops);board.flags=PBF_BLIT_24|PBF_BLIT_32;
    p.pix=pixels;p.w=64;p.h=8;p.bpr=64;p.bpp=1;p.fmt=PF_CLUT8;p.inVram=TRUE;
    p.card=&cards[0];p.bd=&board;
    memset(pixels,0x53,sizeof(pixels));
    fill(&p,0,0,63,7,7,255,FALSE);
    for(i=0;i<64*8;i++)assert(pixels[i]==7);
    memset(pixels,0x53,sizeof(pixels));
    line_cb(&p,0,0,63,7,0,0,&line); /* mask zero: no hardware */
    rp.Mask=255;rp.FgPen=9;
    line_cb(&p,0,0,63,7,0,0,&line);
    for(i=0;i<64;i++)assert(pixels[i]==9);
    for(outcome=PR_FAILED;outcome<=PR_RETRY;outcome++) {
        rp.FgPen=12;rp.BgPen=3;
        for(rp.DrawMode=JAM1;rp.DrawMode<=JAM2;rp.DrawMode++) {
            memset(pixels,0x53,sizeof(pixels));
            tmpl_cb(&p,0,0,7,7,0,0,&text);
            for(i=0;i<8;i++) {
                assert(pixels[i*64]==12);
                assert(pixels[i*64+1]==(rp.DrawMode==JAM2 ? 3 : 0x53));
            }
        }
    }
    outcome=PR_FAILED;p.bpp=3;p.fmt=PF_BGR24;p.bpr=64*3;
    {
        static ULONG tab[256];
        tab[17]=0x123456; tab[19]=0xabcdef; p.rgbTab=tab;
    }
    memset(pixels,0x53,sizeof(pixels));
    before=hw_calls;
    assert(BOARD_CAN(p.bd,fill) && (p.bd->flags&PBF_BLIT_24) && p.inVram);
    fill(&p,0,0,63,7,17,255,FALSE);
    assert(hw_calls>before && hw_fill_colour==0x563412);
    for(i=0;i<64*8;i++)
        assert(pixels[i*3]==0x56 && pixels[i*3+1]==0x34 && pixels[i*3+2]==0x12);
    /* 24-bit line and template paths gated on PBF_BLIT_24 */
    memset(pixels,0x53,sizeof(pixels));
    rp.Mask=255; rp.FgPen=17; rp.BgPen=19; rp.DrawMode=JAM2;
    before=hw_calls;
    line_cb(&p,0,0,63,7,0,0,&line);
    assert(hw_calls>before && hw_line_colour==0x563412);
    for(i=0;i<64;i++)
        assert(pixels[i*3]==0x56 && pixels[i*3+1]==0x34 && pixels[i*3+2]==0x12);
    memset(pixels,0x53,sizeof(pixels));
    before=hw_calls;
    tmpl_cb(&p,0,0,7,7,0,0,&text);
    assert(hw_calls>before && hw_expand_fg==0x563412 && hw_expand_bg==0xefcdab);
    for(i=0;i<8;i++){
        UBYTE *row=pixels+i*p.bpr;
        assert(row[0]==0x56 && row[1]==0x34 && row[2]==0x12);
        assert(row[3]==0xef && row[4]==0xcd && row[5]==0xab);
    }
    p.rgbTab=NULL;
    {
        UBYTE src24[12]={1,2,3,4,5,6,7,8,9,10,11,12};
        UBYTE dst24[12]={13,14,15,16,17,18,19,20,21,22,23,24};
        struct PBitMap sp={0},dp={0};
        struct Surf s={src24,12,3,NULL,NULL,PF_RGB24,NULL,4,1,&sp};
        struct Surf d={dst24,12,3,NULL,NULL,PF_RGB24,NULL,4,1,&dp};
        sp.bd=dp.bd=&board;sp.inVram=dp.inVram=TRUE;
        blit(&s,0,0,&d,0,0,4,1,0x66,255);
        for(i=0;i<sizeof(dst24);i++)
            assert(dst24[i]==(src24[i]^((UBYTE)(i+13))));
    }
    p.bpp=1;p.fmt=PF_CLUT8;p.bpr=64;
    before=hw_calls;rp.DrawMode=COMPLEMENT;
    memset(pixels,0x53,sizeof(pixels));
    tmpl_cb(&p,0,0,7,7,0,0,&text);
    assert(hw_calls==before && pixels[0]==(UBYTE)(0x53^255) && pixels[1]==0x53);
    line_cb(&p,0,0,63,7,0,0,&line);
    assert(hw_calls==before);
    {
        struct Surf s={pixels,64,1,NULL,NULL,PF_CLUT8,NULL,64,8,&p};
        memset(pixels,0x53,sizeof(pixels));
        outcome=PR_FAILED;before=hw_calls;
        blit(&s,0,0,&s,1,0,63,2,0xc0,255);
        assert(hw_calls==before+1 && pixels[1]==0xee && pixels[2]==0x53);
    }
    {
        /* BltMaskBitMapRastPort's "invert through mask" minterm 0x20:
         * icon.library clears the area under the mask to pen 0 first, so
         * combined with the destination it came out an empty box */
        UBYTE spix[8]={0,1,2,3,0,1,2,3},mbits[2]={0xf0,0};
        UWORD spix16[8]={0x0000,0x1234,0xf800,0xffff,0,0,0,0},*d16=(UWORD *)pixels;
        UWORD ptab[256];
        struct PBitMap icon={0};
        struct Surf s={spix,8,1,NULL,NULL,PF_CLUT8,NULL,8,1,&icon};
        struct Surf d={pixels,64,1,NULL,NULL,PF_CLUT8,NULL,64,8,&p};
        struct BlitCtx b={0};
        for(i=0;i<256;i++)ptab[i]=(UWORD)(i*0x0101);
        icon.depth=2; /* a 2-plane icon: pens 0-3 become 3-0, as natively */
        b.src=s;b.mt=0x20;b.mask=255;b.amask=mbits;
        memset(pixels,0,sizeof(pixels));memset(pixels+4,0x53,4);
        blit_masked(&b,&p,&d,0,0,0,0,8,1);
        for(i=0;i<4;i++)assert(pixels[i]==(spix[i]^3));
        for(i=4;i<8;i++)assert(pixels[i]==0x53);
        icon.depth=8;
        blit_masked(&b,&p,&d,0,0,0,0,8,1);
        for(i=0;i<4;i++)assert(pixels[i]==(UBYTE)~spix[i]);
        b.mask=0x0f;memset(pixels,0,8); /* the RastPort's write mask still applies */
        blit_masked(&b,&p,&d,0,0,0,0,8,1);
        for(i=0;i<4;i++)assert(pixels[i]==(UBYTE)(~spix[i]&0x0f));
        icon.depth=2;b.mask=255; /* pens on 16 bit: inverted before the pen table */
        d.bpr=128;d.bpp=2;d.fmt=PF_RGB565BE;d.penTab=ptab;
        memset(pixels,0,sizeof(pixels));
        blit_masked(&b,&p,&d,0,0,0,0,8,1);
        for(i=0;i<4;i++)assert(d16[i]==ptab[spix[i]^3]);
        {
            /* a selected icon without its own image: icon.library blits a
             * 2-plane bitmap with NOT source (0x33) over the image, and on
             * the Amiga only those two planes change - pens 0-3 become
             * 3-0, the destination's other planes stay (native 3.1.4, 16
             * colours). The same through the mask (0x20). */
            UBYTE pl0[2]={0x50,0},pl1[2]={0x30,0}; /* pens 0,1,2,3 in x 0-3 */
            struct BitMap pbm={0};struct Surf ps=s,dd=d;struct BlitCtx pb=b;
            pbm.BytesPerRow=2;pbm.Rows=1;pbm.Depth=2;pbm.Planes[0]=pl0;pbm.Planes[1]=pl1;
            ps.pix=NULL;ps.bpr=2;ps.bpp=0;ps.bm=&pbm;ps.p=NULL;ps.w=16;ps.h=1;
            dd.bpr=64;dd.bpp=1;dd.fmt=PF_CLUT8;dd.penTab=NULL;
            memset(pixels,0,sizeof(pixels));pixels[3]=0x40;
            blit(&ps,0,0,&dd,0,0,4,1,0x33,255);
            assert(pixels[0]==3 && pixels[1]==2 && pixels[2]==1 && pixels[3]==0x40);
            pb.src=ps;pb.mask=255;
            memset(pixels,0,sizeof(pixels));pixels[3]=0x40;
            blit_masked(&pb,&p,&dd,0,0,0,0,8,1);
            assert(pixels[0]==3 && pixels[1]==2 && pixels[2]==1 && pixels[3]==0x40);
        }
        b.src.p=NULL;b.src.pix=(UBYTE *)spix16;b.src.bpr=16;b.src.bpp=2;b.src.fmt=PF_RGB565BE;b.mask=255;
        memset(pixels,0,sizeof(pixels));d16[4]=0x5353;
        blit_masked(&b,&p,&d,0,0,0,0,8,1);
        for(i=0;i<4;i++)assert(d16[i]==(UWORD)~spix16[i]);
        assert(d16[4]==0x5353);
    }
    sideways();
    puts("Overwrite replay and RMW guards passed");return 0;
}
