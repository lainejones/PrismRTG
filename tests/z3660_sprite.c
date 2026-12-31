/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdio.h>
#include "../src/drv_z3660.c"
struct ExpansionBase *ExpansionBase=NULL; /* not common: keeps libnix from auto-opening it */
static UBYTE mailbox[GD_CLUT1],regs[0x2000],stage[1024];
static struct PrismBoard b;static struct Z3Priv p;
#define S16(o) ((WORD)(mailbox[o] << 8 | mailbox[(o) + 1]))
/* the firmware (docs/z3660-hw.md 6): requests noted at the register write,
 * carried out at the vertical blank in the order show, position, hide */
static struct { BOOL showing,show,hide,pos;WORD bx,by,x,y; } fw;
static void take(void)
{
    ULONG op=R32(&b,REG_DMA_OP),s=R32(&b,REG_SPRITE_SHOW);
    if(s==1) fw.show=TRUE;
    if(s==2) fw.hide=TRUE;
    if(op==OP_SPRITE_XY&&fw.showing){fw.bx=S16(GD_X0);fw.by=S16(GD_Y0);fw.pos=TRUE;}
    if(op==OP_SPRITE_BMP) fw.pos=TRUE;
    W32(&b,REG_DMA_OP,0);W32(&b,REG_SPRITE_SHOW,0);
}
static void vblank(void)
{
    if(fw.show) fw.showing=TRUE;
    if(fw.pos){fw.x=fw.bx;fw.y=fw.by;}
    if(fw.hide){fw.x=fw.y=2000;fw.showing=FALSE;}
    fw.show=fw.pos=fw.hide=FALSE;
}
static void show(BOOL on){z3_CursorShow(&b,on);take();}
static void move(WORD x,WORD y){z3_CursorMove(&b,x,y);take();}
static void image(void){static UBYTE img[CURSOR_SIZE*CURSOR_SIZE],rgb[9];z3_CursorImage(&b,img,rgb);take();}
static BOOL at(WORD x,WORD y){return fw.x==x&&fw.y==y;}
static BOOL hidden(void){return fw.y>=1440&&fw.y<2047;}   /* below the picture; 12 bits doubled */
int main(void)
{
    struct PrismMode m={640,480,PF_CLUT8,0,0};
    int i;
    b.regs=regs;b.priv=&p;p.gfxdata=mailbox;p.stage=stage;
    fw.x=fw.y=2000;fw.bx=77;fw.by=88;                       /* a position from before */
    W32(&b,REG_SPRITE_SHOW,0);W32(&b,REG_DMA_OP,0);
    assert(z3_SetMode(&b,&m));
    fw.show=TRUE;vblank();                                  /* the one z3_SetMode waited for */
    z3_CursorShow(&b,FALSE);take();vblank();assert(hidden());
    /* a screen with the pointer comes to the front (pointer_on's calls) */
    image();move(340,290);show(TRUE);vblank();assert(at(340,290));
    /* hidden every tick while a screen has none, then shown in the same frame */
    for(i=0;i<3;i++){show(FALSE);vblank();assert(hidden());}
    show(FALSE);image();move(340,290);show(TRUE);vblank();assert(at(340,290));
    vblank();assert(at(340,290));
    show(FALSE);show(TRUE);vblank();assert(at(340,290));
    /* the other way round: the hide counts */
    show(FALSE);vblank();show(TRUE);show(FALSE);vblank();assert(hidden());
    /* moved while hidden: not shown, and back at the new place at once */
    move(100,120);vblank();assert(hidden());
    show(TRUE);vblank();assert(at(100,120));
    /* an image loaded while hidden does not bring it back */
    show(FALSE);vblank();image();vblank();assert(hidden());
    show(TRUE);vblank();assert(at(100,120));
    move(5,6);show(TRUE);vblank();assert(at(5,6));
    z3_Shutdown(&b);take();vblank();assert(at(2000,2000)&&!fw.showing);
    puts("Z3660 sprite passed");return 0;
}
