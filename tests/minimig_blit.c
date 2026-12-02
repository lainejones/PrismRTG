/* SPDX-License-Identifier: GPL-3.0-only */
/* drv_minimig.c: the blitter of newer cores (BLT_CAPS $B117), on the fake
 * registers with a software model of rtl/rtg_blit.v (docs/minimig-hw.md 4).
 * Fills and copies against a plain C reference; what it declines leaves
 * VRAM alone. */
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
static void same(void){assert(!memcmp(b.vram,ref,MM_FAKE_SIZE));}

int main(void)
{
    static const UBYTE fmt[]={PF_CLUT8,PF_RGB565LE,PF_BGR24,PF_BGRA32},bpp[]={1,2,3,4};
    ULONG k,n=0,dec=0;
    fakeBlitter=1;
    assert(mm_probe(&b));
    b.vramSize=MM_FAKE_SIZE;
    board_defaults(&b);
    assert(b.ops==&mm_ops&&(b.flags&PBF_BLIT_24)&&(b.flags&PBF_BLIT_32)&&
           b.ops->fill&&b.ops->copy&&
           !b.ops->expand&&!b.ops->rop);
    assert(!b.fillRect&&!b.copyRect&&!b.copyBetween);
    for(k=0;k<MM_FAKE_SIZE;k++) ref[k]=b.vram[k]=(UBYTE)rnd(256);

    /* the registers for one fill and one overlapping copy */
    {
        struct PrismSurface s={b.vram,0x100,0x4000,128,64,100,PF_RGB565LE,2,PSF_VRAM};
        assert(board_fill(&b,&s,3,2,50,10,0x1234)==PR_DONE);
        rfill(&s,3,2,50,10,0x1234); same();
        assert(REG(R_BLT_DST)==0&&REG(R_BLT_DST+2)==0x100+2*128+6&&REG(R_BLT_DSTR)==128);
        assert(REG(R_BLT_W)==100&&REG(R_BLT_H)==10&&REG(R_BLT_PAT)==0x1234&&REG(R_BLT_PAT+2)==0x1234);
        assert(board_copy(&b,&s,&s,0,0,5,4,56,20)==PR_DONE);
        rcopy(&s,&s,0,0,5,4,56,20); same();
        assert(REG(R_BLT_SRC+2)==0x100+19*128&&REG(R_BLT_DST+2)==0x100+23*128+10);
        assert(REG(R_BLT_SSTR)==128&&REG(R_BLT_W)==112&&REG(R_BLT_H)==20);
    }
    /* random fills and copies, every depth, within and between surfaces */
    for(k=0;k<3000;k++){
        int f=rnd(4); UBYTE p=bpp[f];
        UWORD wd=8+rnd(120),ht=2+rnd(60),pitch=wd*p+rnd(3)*4;
        ULONG alloc=(ULONG)pitch*ht;
        struct PrismSurface s={b.vram,rnd(MM_FAKE_SIZE-alloc),alloc,pitch,wd,ht,fmt[f],p,PSF_VRAM};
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
            if(rnd(2)) d.offset=rnd(MM_FAKE_SIZE-alloc);   /* another surface */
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
        assert(REG(R_BLT_SSTR)==0&&REG(R_BLT_CMD)==0);
        assert(board_copy(&b,&s,&t,0,0,0,0,64,64)==PR_DECLINED);
        u.flags=0;
        assert(board_fill(&b,&u,0,0,64,64,1)==PR_DECLINED);
        u=s; u.offset=0x8000; u.format=PF_RGB565LE; u.bpp=2; u.width=128;
        assert(board_copy(&b,&s,&u,0,0,0,0,64,64)==PR_DECLINED);
        u=s; u.pitch=16380; u.width=16380; u.height=1; u.allocation=16380; u.offset=0x8000;
        assert(board_fill(&b,&u,0,0,16380,1,1)==PR_DECLINED);       /* > 16376 bytes */
        same();
    }
    /* a blitter that never finishes: failed, and then the CPU does it all */
    {
        struct PrismSurface s={b.vram,0,0x8000,256,256,64,PF_CLUT8,1,PSF_VRAM};
        fakeBlitter=0;
        assert(board_copy(&b,&s,&s,0,0,0,8,256,8)==PR_FAILED);
        assert((b.flags&PBF_ACCEL_BROKEN)&&b.faults==1);
        assert((REG(R_BLT_CMD)&1)==0);
        assert(board_fill(&b,&s,0,0,256,8,1)==PR_DECLINED);
    }
    b.shutdown(&b);
    FreeVec(priv.fakeVram);
    printf("Minimig blitter passed (%lu done, %lu declined)\n",n,dec);return 0;
}
