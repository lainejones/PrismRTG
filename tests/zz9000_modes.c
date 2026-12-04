/* SPDX-License-Identifier: GPL-3.0-only */
/* ZZ9000 mode selection: the firmware presets, the custom modelines Prism
 * computes for other sizes and refresh rates (firmware 2.8.0+), their PLL
 * tuples and the refusals (drv_zz9000.c). */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/drv_zz9000.c"
struct ExpansionBase *ExpansionBase=NULL; /* not common: keeps libnix from auto-opening it */

static struct PrismBoard b;
static struct ZZPriv p;
static UBYTE regs[0x2000];

static LONG chk(UWORD w,UWORD h,UBYTE f,UBYTE hz,struct PrismMode *out,struct ZZCustom *t)
{
    struct PrismMode m={w,h,f,hz,0};UBYTE cm;
    LONG v=zz_check(&b,&m,&cm,t);
    if(v>=0)assert(((v>>8)&0xf)==cm);
    *out=m;return v;
}
/* the pixel clock of a tuple, with a 64-bit product (the driver has none) */
static unsigned long long ref_clock(UWORD mul,UWORD div,UWORD div2)
{
    unsigned long long den=(unsigned long long)div*div2;
    return (100000000ULL*mul+den/2)/den;
}
/* the firmware's resolver (zz_custom_resolve_clock), with 64-bit arithmetic */
static unsigned long long ref_resolve(unsigned long long req,UWORD *rm,UWORD *rd,UWORD *rd2)
{
    unsigned long long best_error=~0ULL,best_hz=0;
    unsigned mul,div,cand;
    if(req<25000000ULL||req>165000000ULL)return 0;
    for(div=1;div<=5&&best_error;div++)
        for(mul=10*div;mul<=64&&mul<=15*div&&best_error;mul++){
            unsigned long long od=100000000ULL*mul/(req*div);
            for(cand=(unsigned)od;cand<=od+1&&best_error;cand++){
                unsigned long long hz,err;
                if(cand<1||cand>128)continue;
                hz=ref_clock(mul,div,cand);
                if(hz<25000000ULL||hz>165000000ULL)continue;
                err=hz>req?hz-req:req-hz;
                if(err<best_error){best_error=err;best_hz=hz;*rm=mul;*rd=div;*rd2=cand;}
            }
        }
    if(!best_hz||best_error>req/200)return 0;
    return best_hz;
}
/* a custom mode is inside the firmware's limits and its tuple gives the clock within 0.5% */
static void sane(const struct ZZCustom *t,UBYTE hz)
{
    unsigned long long clk=ref_clock(t->mul,t->div,t->div2),frame=(unsigned long long)t->htotal*t->vtotal;
    unsigned long long want=frame*hz;
    assert(t->w>=320&&t->w<=2560&&!(t->w&7)&&t->h>=200);
    assert(t->w<t->hstart&&t->hstart<t->hend&&t->hend<t->htotal&&t->htotal<=4095);
    assert(t->h<t->vstart&&t->vstart<t->vend&&t->vend<t->vtotal&&t->vtotal<=4095);
    assert(t->mul>=2&&t->mul<=64&&t->div>=1&&t->div<=5&&t->div2>=1&&t->div2<=128);
    assert(100UL*t->mul>=1000UL*t->div&&100UL*t->mul<=1500UL*t->div);  /* VCO 1000..1500 MHz */
    assert(clk>=25000000ULL&&clk<=165000000ULL);
    assert((want>clk?want-clk:clk-want)*200<=want);                      /* within 0.5% */
    assert(zz_clock_hz(t->mul,t->div,t->div2)==clk);
}
int main(void)
{
    /* every firmware preset: id and the refresh it runs at (zz9000-drivers rtg/mode_timing.h) */
    static const struct {UWORD w,h;UBYTE id,hz;} preset[]={
        {1280,720,0,60},{800,600,1,60},{640,480,2,60},{1024,768,3,60},{1280,1024,4,60},
        {1920,1080,5,60},{720,576,6,50},{720,480,8,60},{640,512,9,60},{1600,1200,10,60},
        {2560,1440,11,30},{640,400,16,60},{1920,800,17,60}};
    struct PrismMode m;struct ZZCustom t;
    ULONG mul,div,div2,req;
    unsigned i;LONG v;
    static const UBYTE fmts[]={PF_CLUT8,PF_RGB565BE,PF_RGB555BE,PF_BGRA32},cms[]={0,1,3,2},bpps[]={1,2,2,4};

    b.regs=regs;b.priv=&p;b.vramSize=0xdf0000;
    p.customCaps=TRUE;

    /* a firmware preset at refresh 0, with and without the capability: the same id, and the
     * refresh it really has */
    for(i=0;i<sizeof(preset)/sizeof(preset[0]);i++){
        UBYTE caps;
        for(caps=0;caps<2;caps++){
            p.customCaps=caps;
            v=chk(preset[i].w,preset[i].h,PF_CLUT8,0,&m,&t);
            assert(v==preset[i].id);
            assert(m.refresh==preset[i].hz&&m.bytesPerRow==preset[i].w);
        }
    }
    p.customCaps=TRUE;
    /* the colour mode is part of the MODE value, and a 15-bit mode is CM_555 */
    for(i=0;i<4;i++){
        v=chk(1280,1024,fmts[i],0,&m,&t);
        assert(v==(4|(cms[i]<<8))&&m.bytesPerRow==1280UL*bpps[i]);
    }
    /* 320x200 and 320x240 stay pixel-doubled presets (640x400 = id 16, 640x480 = id 2) */
    assert(chk(320,200,PF_CLUT8,0,&m,&t)==(16|(3<<12)) && m.refresh==60 && m.bytesPerRow==320);
    assert(chk(320,240,PF_RGB565BE,0,&m,&t)==(2|(1<<8)|(3<<12)) && m.refresh==60);
    assert(chk(320,240,PF_CLUT8,60,&m,&t)==(2|(3<<12)));
    /* a small size at another refresh would need a custom mode, which is never doubled */
    assert(chk(320,240,PF_CLUT8,75,&m,&t)<0);
    assert(chk(400,300,PF_CLUT8,0,&m,&t)>=0 && m.refresh==60);   /* doubled into 800x600 */
    assert(chk(360,270,PF_CLUT8,0,&m,&t)<0);                     /* no preset at twice that */
    /* the refresh within 1 Hz keeps the preset; further out needs a custom mode */
    assert(chk(1920,1080,PF_RGB565BE,59,&m,&t)==(5|(1<<8)) && m.refresh==60);
    assert(chk(1920,1080,PF_RGB565BE,61,&m,&t)==(5|(1<<8)));
    assert(chk(1920,1080,PF_RGB565BE,50,&m,&t)==(ZZ_CHK_CUSTOM|(1<<8)));
    sane(&t,50);assert(m.refresh==50&&t.w==1920&&t.h==1080);
    assert(chk(720,576,PF_CLUT8,50,&m,&t)==6 && m.refresh==50);
    assert(chk(720,576,PF_CLUT8,60,&m,&t)==ZZ_CHK_CUSTOM);       /* its preset is 50 Hz */
    sane(&t,60);
    assert(chk(2560,1440,PF_CLUT8,30,&m,&t)==11);
    assert(chk(2560,1440,PF_CLUT8,60,&m,&t)<0);                  /* over 165 MHz */

    /* 1152x864 at 60 Hz: GTF (a 1520 x 895 frame at 81.6 MHz) */
    assert(chk(1152,864,PF_CLUT8,0,&m,&t)==ZZ_CHK_CUSTOM);
    sane(&t,60);
    assert(m.refresh==60&&m.bytesPerRow==1152);
    assert(t.htotal==1520&&t.vtotal==895&&t.vstart==865&&t.vend==868);
    assert(chk(1152,864,PF_BGRA32,60,&m,&t)==(ZZ_CHK_CUSTOM|(2<<8)) && m.bytesPerRow==1152*4);
    /* 1024x768 at 75 Hz, a preset size at a rate it does not have */
    assert(chk(1024,768,PF_RGB565BE,75,&m,&t)==(ZZ_CHK_CUSTOM|(1<<8)));
    sane(&t,75);assert(m.refresh==75);
    /* a wide, short mode at 30 Hz: GTF's blanking share bottoms out at 20% instead of wrapping */
    assert(chk(2560,320,PF_CLUT8,30,&m,&t)==ZZ_CHK_CUSTOM);
    sane(&t,30);assert(t.htotal==3200&&m.refresh==30);
    /* the PrismPrefs rates and sizes: whatever is accepted is inside the limits, and the rate
     * that comes back is the one asked for */
    {static const UBYTE rates[]={0,60,70,72,75};
     static const UWORD sizes[][2]={{640,480},{800,600},{1024,768},{1280,720},{1280,1024},{1280,800},
         {1440,900},{1600,900},{1680,1050},{1366,768},{1600,1200},{1920,1200},{1152,864},{960,540},{1360,768}};
     unsigned s,r;
     for(s=0;s<sizeof(sizes)/sizeof(sizes[0]);s++)
        for(r=0;r<5;r++){
            v=chk(sizes[s][0],sizes[s][1],PF_CLUT8,rates[r],&m,&t);
            if(v<0)continue;
            if(v&ZZ_CHK_CUSTOM){sane(&t,m.refresh);assert(m.refresh==(rates[r]?rates[r]:60));}
        }}
    /* 1920x1200 at 60 Hz needs more than 165 MHz with GTF: CVT reduced blanking (a line of
     * w + 160 pixels, 6 lines of vertical sync at 16:10) */
    assert(chk(1920,1200,PF_CLUT8,60,&m,&t)==ZZ_CHK_CUSTOM);
    sane(&t,60);
    assert(t.htotal==2080&&t.hstart==1968&&t.hend==2000);
    assert(t.vstart==1203&&t.vend==1209&&t.vtotal==1235);
    assert(ref_clock(t.mul,t.div,t.div2)<=165000000ULL && m.refresh==60);
    assert(chk(1920,1200,PF_CLUT8,0,&m,&t)==ZZ_CHK_CUSTOM);
    /* 2560x1600 does not fit the firmware's 165 MHz at any blanking */
    assert(chk(2560,1600,PF_CLUT8,60,&m,&t)<0);
    assert(chk(2560,1600,PF_CLUT8,0,&m,&t)<0);
    /* widths: a multiple of 8, 320..2560 */
    assert(chk(1004,768,PF_CLUT8,60,&m,&t)<0);
    assert(chk(2568,768,PF_CLUT8,30,&m,&t)<0);
    assert(chk(1000,700,PF_CLUT8,0,&m,&t)==ZZ_CHK_CUSTOM);
    sane(&t,60);
    /* no clock for a frame this slow, none for one this fast */
    assert(chk(640,480,PF_CLUT8,30,&m,&t)<0);                    /* under 25 MHz */
    assert(chk(1280,1024,PF_CLUT8,120,&m,&t)<0);                 /* over 165 MHz */

    /* a firmware without custom modes shows presets only, as before: the refresh is ignored */
    p.customCaps=FALSE;
    assert(chk(1152,864,PF_CLUT8,0,&m,&t)<0);
    assert(chk(1152,864,PF_CLUT8,60,&m,&t)<0);
    assert(chk(1920,1200,PF_CLUT8,60,&m,&t)<0);
    assert(chk(1024,768,PF_CLUT8,75,&m,&t)==3 && m.refresh==60);
    assert(chk(1920,1080,PF_CLUT8,50,&m,&t)==5);
    assert(chk(320,240,PF_CLUT8,0,&m,&t)==(2|(3<<12)));
    p.customCaps=TRUE;

    /* a mode whose rows do not fit the card's memory, for the preset and the custom path;
     * the bytes are what counts */
    assert(chk(2560,1440,PF_BGRA32,0,&m,&t)<0);                  /* 14.7 MB: past the capture buffer */
    assert(chk(2560,1440,PF_RGB565BE,0,&m,&t)>=0);
    b.vramSize=1152UL*864*2;
    assert(chk(1152,864,PF_RGB565BE,60,&m,&t)>=0);
    assert(chk(1152,864,PF_BGRA32,60,&m,&t)<0);
    b.vramSize=0xdf0000;
    /* formats the board does not have; an oversized (autoscroll) row */
    assert(chk(800,600,PF_RGB565LE,0,&m,&t)<0);
    assert(chk(800,600,PF_RGB24,0,&m,&t)<0);
    {struct PrismMode am={1152,864,PF_CLUT8,0,0,2048};UBYTE cm;
     assert(zz_check(&b,&am,&cm,&t)==ZZ_CHK_CUSTOM && am.bytesPerRow==2048);
     am.pitchPixels=1000;assert(zz_check(&b,&am,&cm,&t)<0);}
    /* a refused mode is not changed */
    {struct PrismMode rm={1152,864,PF_CLUT8,200,0,0};UBYTE cm;
     assert(zz_check(&b,&rm,&cm,&t)<0&&rm.refresh==200&&rm.bytesPerRow==0);}

    /* the PLL tuple's clock is the firmware's (zz_custom_clock_hz) for every tuple, legal or not */
    for(mul=0;mul<=70;mul++)
        for(div=0;div<=6;div++)
            for(div2=0;div2<=130;div2+=(div2>=126||div2<4)?1:7){
                ULONG got=zz_clock_hz(mul,div,div2);
                if(mul<2||mul>64||div<1||div>5||div2<1||div2>128||100*mul<1000*div||100*mul>1500*div)
                    assert(got==0);
                else assert(got==ref_clock(mul,div,div2));
            }
    for(mul=2;mul<=64;mul++)
        for(div=1;div<=5;div++)
            if(100*mul>=1000*div&&100*mul<=1500*div)
                for(div2=1;div2<=128;div2++)assert(zz_clock_hz(mul,div,div2)==ref_clock(mul,div,div2));
    /* ... and the nearest tuple for a request is the one the firmware picks, over the whole range */
    for(req=24000000UL;req<=166000000UL;req+=99991UL){
        struct ZZCustom a={0},c={0};
        UWORD rm=0,rd=0,rd2=0;
        unsigned long long want=ref_resolve(req,&rm,&rd,&rd2);
        ULONG got=zz_resolve_clock(req,&a);
        assert(got==want);
        if(want)assert(a.mul==rm&&a.div==rd&&a.div2==rd2);
        else assert(a.mul==0);
        (void)c;
    }
    /* the ends of the range are in, one Hz outside is out */
    {struct ZZCustom a;UWORD rm,rd,rd2;
     assert(zz_resolve_clock(25000000UL,&a)==ref_resolve(25000000ULL,&rm,&rd,&rd2)&&a.mul==rm);
     assert(zz_resolve_clock(165000000UL,&a)==ref_resolve(165000000ULL,&rm,&rd,&rd2)&&a.mul==rm);
     assert(zz_resolve_clock(24999999UL,&a)==0&&zz_resolve_clock(165000001UL,&a)==0);}

    /* SetMode: a custom mode is staged and committed with the real colour mode; a status that is
     * not OK (the register file here just reads back what was written) leaves the mode as it was */
    {struct PrismMode sm={1152,864,PF_RGB555BE,60,0,0};
     p.mode=3;p.isCustom=FALSE;p.colormode=CM_8BIT;p.width=640;p.capture=TRUE;
     assert(!zz_SetMode(&b,&sm));
     assert(R16(&b,REG_CUSTOM_SELECT)==CUSTOM_SLOT);
     assert(R16(&b,REG_CUSTOM_COMMIT)==(CUSTOM_SLOT|(CM_555<<8)));
     assert(R16(&b,REG_CUSTOM_PARAM)==CP_DIV2 && R16(&b,REG_CUSTOM_VALUE)>=1);
     assert(!p.isCustom&&p.mode==3&&p.colormode==CM_8BIT&&p.width==640);
     assert(R16(&b,REG_MODE)==0);                                  /* no preset write */
     /* the Amiga's video was on the monitor: the capture goes back on */
     assert(p.capture&&R16(&b,REG_CAPTURE)==1);
     /* an RTG screen was: the capture stays off */
     p.capture=FALSE;
     assert(!zz_SetMode(&b,&sm)&&!p.capture&&R16(&b,REG_CAPTURE)==0);
     /* PrismTest borrowing the card: saveState leaves the capture state alone, so a failed
      * commit on the Amiga's video still puts it back */
     p.capture=TRUE;zz_SaveState(&b);
     assert(!zz_SetMode(&b,&sm)&&p.capture&&R16(&b,REG_CAPTURE)==1);}
    /* a preset still goes through MODE, colour mode in bits 11-8 */
    {struct PrismMode sm={1280,1024,PF_RGB565BE,0,0,0};
     assert(zz_SetMode(&b,&sm)&&!p.isCustom&&p.mode==(4|(1<<8))&&R16(&b,REG_MODE)==(4|(1<<8)));
     assert(p.colormode==CM_565&&p.width==1280&&R16(&b,REG_CAPTURE)==0);}
    puts("ZZ9000 modes passed");return 0;
}
