/* SPDX-License-Identifier: GPL-3.0-only */
/* drv_minimig.c: the versioned blitter on fake registers with a software
 * model of rtl/rtg_blit.v. Operations are checked against plain C
 * references; declined jobs leave the destination alone. */
#include <assert.h>
#include <stdio.h>
#define MINIMIG_FAKE
#define MM_FAKE_SIZE 0x10000UL
#include "../src/drv_minimig.c"
struct ExpansionBase *ExpansionBase=NULL;
#define REG(off) fakeRegs[(off)/2]
static struct PrismBoard b;
static UBYTE ref[MM_FAKE_SIZE];
static ULONG seed=1;
static ULONG rnd(ULONG n){seed=seed*1103515245UL+12345;return (seed>>8)%n;}

static void rfill(const struct PrismSurface *s,UWORD x,UWORD y,UWORD w,UWORD h,ULONG c)
{
    UWORD i,j; int k;
    for(j=0;j<h;j++) for(i=0;i<w;i++){
        UBYTE *o=ref+s->offset+(ULONG)(y+j)*s->pitch+(ULONG)(x+i)*s->bpp;
        for(k=0;k<s->bpp;k++) o[k]=(UBYTE)(c>>(8*(s->bpp-1-k)));
    }
}
static void rcopy(const struct PrismSurface *s,const struct PrismSurface *d,
                  UWORD sx,UWORD sy,UWORD dx,UWORD dy,UWORD w,UWORD h)
{
    static UBYTE tmp[MM_FAKE_SIZE];
    ULONG wb=(ULONG)w*s->bpp; UWORD j;
    for(j=0;j<h;j++) memcpy(tmp+(ULONG)j*wb,ref+s->offset+(ULONG)(sy+j)*s->pitch+(ULONG)sx*s->bpp,wb);
    for(j=0;j<h;j++) memcpy(ref+d->offset+(ULONG)(dy+j)*d->pitch+(ULONG)dx*d->bpp,tmp+(ULONG)j*wb,wb);
}
static void rline(const struct PrismSurface *d,UWORD x,UWORD y,WORD dx,WORD dy,ULONG c)
{
    UWORD ax=dx<0?-dx:dx,ay=dy<0?-dy:dy,major=ax>=ay?ax:ay,minor=ax>=ay?ay:ax;
    WORD px=x,py=y,ex=dx<0?-1:1,ey=dy<0?-1:1;
    UWORD err=major>>1,i,k;
    for(i=0;i<=major;i++){
        UBYTE *o=ref+d->offset+(ULONG)py*d->pitch+(ULONG)px*d->bpp;
        for(k=0;k<d->bpp;k++) o[k]=(UBYTE)(c>>(8*(d->bpp-k-1)));
        err+=minor;
        if(ax>=ay) px+=ex; else py+=ey;
        if(err>=major){ err-=major; if(ax>=ay) py+=ey; else px+=ex; }
    }
}
static void rexpand(const struct PrismSurface *d,UWORD x,UWORD y,UWORD w,UWORD h,
                    const UBYTE *src,ULONG mod,ULONG fg,ULONG bg,BOOL tr)
{
    UWORD yy,xx,k;
    for(yy=0;yy<h;yy++) for(xx=0;xx<w;xx++){
        BOOL set=(src[(ULONG)yy*mod+(xx>>3)]&(0x80>>(xx&7)))!=0;
        if(set||!tr){
            ULONG c=set?fg:bg;
            UBYTE *o=ref+d->offset+(ULONG)(y+yy)*d->pitch+(ULONG)(x+xx)*d->bpp;
            for(k=0;k<d->bpp;k++) o[k]=(UBYTE)(c>>(8*(d->bpp-k-1)));
        }
    }
}
static void rplanar(const struct PrismPlanar *p,const struct PrismSurface *d,
                    UWORD sx,UWORD sy,UWORD dx,UWORD dy,UWORD w,UWORD h)
{
    UWORD yy,xx,k,plane; UBYTE pen;
    for(yy=0;yy<h;yy++) for(xx=0;xx<w;xx++){
        pen=0;
        for(plane=0;plane<p->bitmap->Depth;plane++){
            const UBYTE *src=p->bitmap->Planes[plane];
            if(src==(const UBYTE *)-1 ||
               (src&&src[(ULONG)(sy+yy)*p->bitmap->BytesPerRow+((sx+xx)>>3)]&
                    (0x80>>((sx+xx)&7))))
                pen|=1<<plane;
        }
        if(d->bpp==1) ref[d->offset+(ULONG)(dy+yy)*d->pitch+dx+xx]=pen;
        else{
            ULONG c=p->pens16?(ULONG)p->pens16[pen]:p->colours[pen];
            UBYTE *o=ref+d->offset+(ULONG)(dy+yy)*d->pitch+(ULONG)(dx+xx)*d->bpp;
            UBYTE r=c>>16,g=c>>8,blue=c;
            if(p->pens16){
                for(k=0;k<d->bpp;k++) o[k]=(UBYTE)(c>>(8*(d->bpp-k-1)));
            }else if(d->format==PF_RGB565LE){
                UWORD v=(UWORD)(((r>>3)<<11)|((g>>2)<<5)|(blue>>3));
                o[0]=(UBYTE)v;o[1]=(UBYTE)(v>>8);
            }else if(d->format==PF_RGB555LE){
                UWORD v=(UWORD)(((r>>3)<<10)|((g>>3)<<5)|(blue>>3));
                o[0]=(UBYTE)v;o[1]=(UBYTE)(v>>8);
            }else if(d->format==PF_BGR24){
                o[0]=blue;o[1]=g;o[2]=r;
            }else if(d->format==PF_BGRA32){
                o[0]=blue;o[1]=g;o[2]=r;o[3]=0;
            }
        }
    }
}
static void same(void){assert(!memcmp(b.vram,ref,MM_FAKE_SIZE));}
static void stage_expected(void){
    memcpy(ref+b.vramSize,b.vram+b.vramSize,MM_FAKE_SIZE-b.vramSize);
    same();
}

int main(void)
{
    static const UBYTE fmt[]={PF_CLUT8,PF_RGB565LE,PF_BGR24,PF_BGRA32},bpp[]={1,2,3,4};
    ULONG k,n=0,dec=0;
    fakeBlitter=1;
    assert(mm_probe(&b));
    assert(b.vramSize==MM_FAKE_SIZE-MM_STAGE_SIZE);
    board_defaults(&b);
    assert(b.ops==&mm_ops&&(b.flags&PBF_BLIT_24)&&(b.flags&PBF_BLIT_32)&&
           b.ops->fill&&b.ops->copy&&
           b.ops->expand&&b.ops->line&&b.ops->planar&&!b.ops->rop);
    assert(!b.fillRect&&!b.copyRect&&!b.copyBetween);
    for(k=0;k<MM_FAKE_SIZE;k++) ref[k]=b.vram[k]=(UBYTE)rnd(256);

    /* the registers for one fill and one overlapping copy */
    {
        struct PrismSurface s={b.vram,0x100,0x4000,128,64,100,PF_RGB565LE,2,PSF_VRAM};
        assert(board_fill(&b,&s,3,2,50,10,0x1234)==PR_DONE);
        rfill(&s,3,2,50,10,0x1234); same();
        assert(REG(R_BLT_DST)==0&&REG(R_BLT_DST+2)==0x100+2*128+6&&REG(R_BLT_DSTR)==128);
        assert(REG(R_BLT_W)==100&&REG(R_BLT_H)==10&&
               REG(R_BLT_ARG0)==0x1234&&REG(R_BLT_ARG0+2)==0x1234);
        assert(board_copy(&b,&s,&s,0,0,5,4,56,20)==PR_DONE);
        rcopy(&s,&s,0,0,5,4,56,20); same();
        assert(REG(R_BLT_SRC+2)==0x100+19*128&&REG(R_BLT_DST+2)==0x100+23*128+10);
        assert(REG(R_BLT_SSTR)==128&&REG(R_BLT_W)==112&&REG(R_BLT_H)==20);
    }
    /* line, text and planar conversion through the same descriptor/status path */
    {
        static UBYTE tmpl[20]={0x91,0x22,0x04,0x81,0x40,
                               0x55,0xaa,0x03,0x84,0x22,
                               0xff,0x10,0x00,0x01,0x20,
                               0x80,0x7f,0x08,0x44,0x11};
        static UBYTE pl0[8]={0x91,0x20,0x03,0x80};
        static UBYTE pl1[8]={0x4a,0x10,0x70,0x01};
        static UBYTE pl2[8]={0x25,0xc0,0x0f,0xf0};
        static ULONG colours[8]={
            0x112233,0x445566,0x778899,0xaabbcc,
            0x102030,0x405060,0x708090,0xc0d0e0
        };
        struct PrismSurface line={b.vram,0x200,0x2000,192,64,32,PF_BGR24,3,PSF_VRAM};
        struct PrismSurface text=line,deep={
            b.vram,0x3000,0x4000,128,24,16,PF_BGRA32,4,PSF_VRAM
        };
        struct BitMap bm;
        struct PrismPlanar planar={&bm,colours,0};
        static UWORD pens[256];
        memset(&bm,0,sizeof(bm));
        bm.BytesPerRow=2; bm.Rows=4; bm.Depth=3;
        bm.Planes[0]=pl0; bm.Planes[1]=pl1; bm.Planes[2]=pl2;
        assert(board_line(&b,&line,3,4,19,11,0x123456)==PR_DONE);
        rline(&line,3,4,19,11,0x123456); stage_expected();
        assert(board_expand(&b,&text,5,2,17,4,tmpl,5,
                            0x112233,0xaabbcc,TRUE)==PR_DONE);
        rexpand(&text,5,2,17,4,tmpl,5,0x112233,0xaabbcc,TRUE);
        stage_expected();
        /* Contiguous template (mod == rb) opaque expansion */
        assert(board_expand(&b,&text,2,6,16,4,tmpl,2,
                            0x445566,0x778899,FALSE)==PR_DONE);
        rexpand(&text,2,6,16,4,tmpl,2,0x445566,0x778899,FALSE);
        stage_expected();
        assert(board_planar(&b,&planar,&deep,0,0,2,3,13,4,0xc0,0xff)==PR_DONE);
        rplanar(&planar,&deep,0,0,2,3,13,4); stage_expected();

        /* Existing 16-bit pen-table words are already in VRAM byte order,
         * staged right-aligned in 32-bit big-endian palette entries. */
        {
            struct PrismSurface d16={
                b.vram,0x5000,0x1800,128,64,32,PF_RGB565LE,2,PSF_VRAM
            };
            struct PrismSurface d15={
                b.vram,0x5000,0x1800,128,64,32,PF_RGB555LE,2,PSF_VRAM
            };
            struct PrismPlanar p16={&bm,colours,pens};
            struct PrismPlanar p16rgb={&bm,colours,0};
            const ULONG *pal=(const ULONG *)(b.vram+b.vramSize);
            UWORD i;
            for(i=0;i<256;i++) pens[i]=(UWORD)(0x1200+i);
            bm.BytesPerRow=2; bm.Rows=4; bm.Depth=3;
            assert(board_planar(&b,&p16,&d16,0,0,1,2,13,4,0xc0,0xff)==PR_DONE);
            assert(pal[0]==0x00001200UL&&pal[7]==0x00001207UL);
            rplanar(&p16,&d16,0,0,1,2,13,4); stage_expected();
            assert(board_planar(&b,&p16rgb,&d16,0,0,1,2,13,4,0xc0,0xff)==PR_DONE);
            rplanar(&p16rgb,&d16,0,0,1,2,13,4); stage_expected();
            assert(board_planar(&b,&p16rgb,&d15,0,0,1,2,13,4,0xc0,0xff)==PR_DONE);
            rplanar(&p16rgb,&d15,0,0,1,2,13,4); stage_expected();
        }

        /* 8-plane, 24-bit conversion must stage all 256 right-aligned entries. */
        {
            static UBYTE planes[8][8]={
                {1,2,4,8,16,32,64,128},{2,4,8,16,32,64,128,1},
                {4,8,16,32,64,128,1,2},{8,16,32,64,128,1,2,4},
                {16,32,64,128,1,2,4,8},{32,64,128,1,2,4,8,16},
                {64,128,1,2,4,8,16,32},{128,1,2,4,8,16,32,64}
            };
            static ULONG colors256[256];
            struct PrismSurface d24={
                b.vram,0x7000,0x2400,160,48,24,PF_BGR24,3,PSF_VRAM
            };
            struct PrismPlanar p24={&bm,colors256,0};
            const ULONG *pal=(const ULONG *)(b.vram+b.vramSize);
            UWORD i;
            for(i=0;i<256;i++) colors256[i]=0x010203UL*i;
            bm.BytesPerRow=2; bm.Rows=4; bm.Depth=8;
            for(i=0;i<8;i++) bm.Planes[i]=planes[i];
            assert(board_planar(&b,&p24,&d24,0,0,1,2,13,4,0xc0,0xff)==PR_DONE);
            assert(pal[1]==0x00030201UL);
            rplanar(&p24,&d24,0,0,1,2,13,4); stage_expected();
        }

        /* Unaligned sx (both tail_next false and true), NULL and -1 planes. */
        {
            static UBYTE up0[16]={0xa5,0x3c,0x91,0x5e, 0x11,0x22,0x33,0x44,
                                  0xf0,0x0f,0x81,0x7e, 0x55,0xaa,0x01,0x80};
            static UBYTE up1[16]={0x5a,0xc3,0x6e,0xa1, 0xee,0xdd,0xcc,0xbb,
                                  0x0f,0xf0,0x7e,0x81, 0xaa,0x55,0xfe,0x7f};
            struct PrismSurface d16={
                b.vram,0x5000,0x1800,128,64,32,PF_RGB565LE,2,PSF_VRAM
            };
            struct PrismPlanar pu={&bm,colours,pens};
            UWORD sx, w;
            memset(&bm,0,sizeof(bm));
            bm.BytesPerRow=4; bm.Rows=4; bm.Depth=4;
            bm.Planes[0]=up0; bm.Planes[1]=NULL;
            bm.Planes[2]=up1; bm.Planes[3]=(PLANEPTR)-1;
            for(sx=1;sx<8;sx++) for(w=1;w<=17;w+=4){
                const UBYTE *staged=b.vram+b.vramSize+1024;
                ULONG rb=(w+7)>>3,ps=rb*4;
                UBYTE tmask=(UBYTE)(0xff<<(8-(w&7)));
                UWORD pl,rw;
                assert(board_planar(&b,&pu,&d16,sx,0,2,1,w,4,0xc0,0xff)==PR_DONE);
                for(pl=0;pl<4;pl++) for(rw=0;rw<4;rw++)
                    assert((staged[pl*ps+rw*rb+rb-1]&~tmask)==0);
                rplanar(&pu,&d16,sx,0,2,1,w,4); stage_expected();
            }
            /* Byte-aligned sx == 0 with BytesPerRow > rb (interleaved/wider source) */
            {
                const UBYTE *staged=b.vram+b.vramSize+1024;
                UWORD pl,rw;
                assert(board_planar(&b,&pu,&d16,0,0,2,1,13,4,0xc0,0xff)==PR_DONE);
                for(pl=0;pl<4;pl++) for(rw=0;rw<4;rw++)
                    assert((staged[pl*8+rw*2+1]&0x07)==0);
                rplanar(&pu,&d16,0,0,2,1,13,4); stage_expected();
            }
        }

        /* Multi-tile planar blit (h > tile in MM_STAGE_SIZE = 8192). */
        {
            static UBYTE tile_plane[32*35];
            struct PrismSurface d16={
                b.vram,0x1000,0x5000,512,256,35,PF_RGB565LE,2,PSF_VRAM
            };
            struct PrismPlanar pm={&bm,colours,pens};
            UWORD i;
            for(i=0;i<sizeof(tile_plane);i++) tile_plane[i]=(UBYTE)(i*37+11);
            memset(&bm,0,sizeof(bm));
            bm.BytesPerRow=32; bm.Rows=35; bm.Depth=8;
            for(i=0;i<8;i++)
                bm.Planes[i]=(i==1)?NULL:(i==6)?(PLANEPTR)-1:tile_plane;
            assert(board_planar(&b,&pm,&d16,0,0,0,0,256,35,0xc0,0xff)==PR_DONE);
            rplanar(&pm,&d16,0,0,0,0,256,35); stage_expected();
        }
    }
    /* random fills and copies, every depth, within and between surfaces */
    for(k=0;k<3000;k++){
        int f=rnd(4); UBYTE p=bpp[f];
        UWORD wd=8+rnd(120),ht=2+rnd(60),pitch=wd*p+rnd(3)*4;
        ULONG alloc=(ULONG)pitch*ht;
        struct PrismSurface s={b.vram,rnd(b.vramSize-alloc),alloc,pitch,wd,ht,fmt[f],p,PSF_VRAM};
        struct PrismSurface d=s;
        UWORD w=1+rnd(wd),h=1+rnd(ht),x=rnd(wd-w+1),y=rnd(ht-h+1);
        enum PrismResult r;
        if(rnd(2)){
            ULONG c=rnd(0x10000)<<16|rnd(0x10000);
            if(p<4) c&=(1UL<<(8*p))-1;
            r=board_fill(&b,&d,x,y,w,h,c);
            if(r==PR_DONE) rfill(&d,x,y,w,h,c);
        }else{
            UWORD sx=rnd(wd-w+1),sy=rnd(ht-h+1);
            if(rnd(2)) d.offset=rnd(b.vramSize-alloc);     /* another surface */
            r=board_copy(&b,&s,&d,sx,sy,x,y,w,h);
            if(r==PR_DONE) rcopy(&s,&d,sx,sy,x,y,w,h);
        }
        assert(r==PR_DONE||r==PR_DECLINED);
        if(r==PR_DONE) n++; else dec++;
        same();
    }
    assert(n>1000&&dec>300);
    /* declined: small jobs, 24-bit single rows, beyond the line buffer,
     * overlapping different surfaces, mixed depths, not in VRAM */
    {
        struct PrismSurface s={b.vram,0,0x8000,256,256,64,PF_CLUT8,1,PSF_VRAM},t=s,u=s;
        struct PrismSurface q={b.vram,0,0x3000,768,256,16,PF_BGR24,3,PSF_VRAM};
        t.offset=0x80; t.allocation=0x7000;
        assert(board_fill(&b,&s,0,0,16,16,1)==PR_DECLINED);         /* 256 bytes */
        assert(board_fill(&b,&q,0,0,256,1,1)==PR_DECLINED);
        assert(board_fill(&b,&q,0,0,256,2,0x123456)==PR_DONE);
        rfill(&q,0,0,256,2,0x123456); same();
        assert(REG(R_BLT_SSTR)==0&&((REG(R_BLT_STAT)>>8)&15)==BC_COPY);
        assert(board_copy(&b,&s,&t,0,0,0,0,64,64)==PR_DECLINED);
        u.flags=0;
        assert(board_fill(&b,&u,0,0,64,64,1)==PR_DECLINED);
        u=s; u.offset=0x5000; u.allocation=0x4000; u.format=PF_RGB565LE; u.bpp=2; u.width=128;
        assert(board_copy(&b,&s,&u,0,0,0,0,64,64)==PR_DECLINED);
        u=s; u.pitch=16380; u.width=16380; u.height=1; u.allocation=16380; u.offset=0x8000;
        assert(board_fill(&b,&u,0,0,16380,1,1)==PR_DECLINED);       /* > 16376 bytes */
        /* Line delta past hardware +/-4095 limit and template width*bpp > bltMaxW */
        {
            static UBYTE big_tmpl[512];
            struct PrismSurface wide={b.vram,0,5000,5000,5000,1,PF_CLUT8,1,PSF_VRAM};
            struct PrismSurface wide32={b.vram,0,16380,16380,4095,1,PF_BGRA32,4,PSF_VRAM};
            assert(board_line(&b,&wide,0,0,4096,0,1)==PR_DECLINED);
            assert(board_line(&b,&wide,4096,0,-4096,0,1)==PR_DECLINED);
            assert(board_expand(&b,&wide32,0,0,4095,1,big_tmpl,512,1,0,FALSE)==PR_DECLINED);
        }
        same();
    }
    /* A fill advertised without copy must not modify a 24-bit destination. */
    {
        struct PrismSurface s={b.vram,0,0x8000,256,256,32,PF_BGR24,3,PSF_VRAM};
        UWORD caps=priv.bltCaps;
        priv.bltCaps=BLT_CAP_FILL;
        assert(board_fill(&b,&s,0,0,32,8,0x123456)==PR_DECLINED);
        same();
        priv.bltCaps=caps;
    }
    /* a blitter that never finishes: the driver itself marks acceleration
     * broken on timeout, and later calls decline without spinning again */
    {
        struct PrismSurface s={b.vram,0,0x8000,256,256,64,PF_CLUT8,1,PSF_VRAM};
        fakeBlitter=0;
        assert(b.ops->copy(&b,&s,&s,0,0,0,8,256,8)==PR_FAILED);
        assert(b.flags&PBF_ACCEL_BROKEN);
        assert((REG(R_BLT_STAT)&BLT_STATUS_BUSY)==0);
        assert(b.ops->fill(&b,&s,0,0,256,8,1)==PR_DECLINED);
        b.flags&=~PBF_ACCEL_BROKEN;
        assert(board_copy(&b,&s,&s,0,0,0,8,256,8)==PR_FAILED);
        assert((b.flags&PBF_ACCEL_BROKEN)&&b.faults==1);
        assert(board_fill(&b,&s,0,0,256,8,1)==PR_DECLINED);
    }
    b.shutdown(&b);
    FreeVec(priv.fakeVram);
    printf("Minimig blitter passed (%lu done, %lu declined)\n",n,dec);return 0;
}
