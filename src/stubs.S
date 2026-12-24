| SPDX-License-Identifier: GPL-3.0-only
| Copyright (C) 2026 Laine Jones
| stubs.S - register-saving trampolines for PrismD's graphics patches.
|
| stub_X: save d0-d7/a0-a6, call h_X(struct Regs *). If it returns 0, put
| every register back and continue in the original function (o_X); else
| put the registers back from the frame (r->d[0] = the result) and return.

        .text

| A patch runs on the stack of whoever called: Kickstart 3.1 gives the CON:
| handler 3200 bytes, and Intuition and layers have used most of them when
| PrismD is reached. Its deepest chain is about 1.5 KB (tests/stack_audit.sh)
| and the system calls at the end of it come on top, so with less
| than STACK_LOW left the call moves to a stack of PrismD's.
| Branches to \low then; uses d0 and a0. On the supervisor stack the
| difference is far from a small positive number: never low.
| Every patched call pays for this, and 1.5% of a short line was too much on
| a 68030 (2026-12-23), so the address of SysBase->ThisTask is part of the
| instruction: low_sites() in prismd.c writes it into every place listed in
| lowSites, before the patches go in.
        .equ    STACK_LOW, 2400
        .equ    ThisTask, 276
        .equ    tc_SPLower, 58
        .data
        .even
        .globl _lowSites
_lowSites:
        .text
        .macro LOWSTACK low, limit=STACK_LOW
97:     .word   0x2079                          | movea.l (address).l,a0
        .long   0
        .data
        .long   97b+2
        .text
        move.l  sp,d0
        sub.l   tc_SPLower(a0),d0
        cmp.l   #\limit,d0
        bcs.s   \low
        .endm

| ULONG low_call(APTR fn, ULONG a, ULONG b): fn(a, b) on a stack of
| PrismD's, or on this one if there is no memory for one. The task gets the
| new bounds too, so a patch called from in there finds plenty and stays.
| Not exec's StackSwap: its Disable and Enable write to the custom chips,
| and with a 4 KB stack, which most programs have, that is paid on every
| call (RectFill 14% slower on the A4000). Forbid is enough: only a task
| switch could see the bounds and the pointer disagree. A free stack holds
| the next free one in its first longword, one in use the caller's lower
| and upper bound and stack pointer.
        .equ    LOW_SIZE, 8192                  | prismint.h has it too
        .equ    TDNestCnt, 295
        .equ    tc_SPUpper, 62
        .equ    Permit, -138
        .globl _low_call
_low_call:
        movem.l d2/a2-a3/a6,-(sp)
        movea.l 20(sp),a2
        movea.l _SysBase,a6
        addq.b  #1,TDNestCnt(a6)                | Forbid
        move.l  _lowStacks,d0
        beq.s   3f
        movea.l d0,a3
        move.l  (a3),_lowStacks
1:      move.l  24(sp),d0
        move.l  28(sp),d1
        movea.l ThisTask(a6),a1
        move.l  tc_SPLower(a1),(a3)
        move.l  tc_SPUpper(a1),4(a3)
        move.l  sp,8(a3)
        lea     16(a3),a0
        move.l  a0,tc_SPLower(a1)
        lea     LOW_SIZE(a3),a0
        move.l  a0,tc_SPUpper(a1)
        movea.l a0,sp
        move.l  d1,-(sp)
        move.l  d0,-(sp)
        jsr     Permit(a6)
        jsr     (a2)
        move.l  d0,d2
        addq.b  #1,TDNestCnt(a6)
        movea.l ThisTask(a6),a1
        move.l  (a3),tc_SPLower(a1)
        move.l  4(a3),tc_SPUpper(a1)
        movea.l 8(a3),sp
        move.l  _lowStacks,(a3)
        move.l  a3,_lowStacks
        jsr     Permit(a6)
        move.l  d2,d0
2:      movem.l (sp)+,d2/a2-a3/a6
        rts
| none free: a new one
3:      jsr     Permit(a6)
        jsr     _low_new
        tst.l   d0
        beq.s   4f
        movea.l d0,a3
        addq.b  #1,TDNestCnt(a6)
        bra.s   1b
4:      move.l  28(sp),-(sp)
        move.l  28(sp),-(sp)
        jsr     (a2)
        addq.l  #8,sp
        bra.s   2b

| The patches written as plain C functions with register arguments
| (prismd.c P_X): low_X is what goes into the library
        .macro LOWP name, limit=STACK_LOW
        .globl _low_\name
_low_\name:
        move.l  a0,-(sp)
        move.l  d0,-(sp)
        LOWSTACK 8f, \limit
        move.l  (sp)+,d0
        movea.l (sp)+,a0
        jra     _P_\name
8:      move.l  (sp)+,d0
        movea.l (sp)+,a0
        movem.l d0-d7/a0-a6,-(sp)
        move.l  sp,-(sp)
        pea     _P_\name
        pea     _call_regs
        jsr     _low_call
        lea     12(sp),sp
        movem.l (sp)+,d0-d7/a0-a6               | d0: the result
        rts
        .endm

        LOWP GetDisplayInfoData
        LOWP MakeVPort
        LOWP MrgCop
        LOWP LoadView
        LOWP SetRGB32
        LOWP LoadRGB32
        LOWP SetRGB4
        LOWP LoadRGB4
| Opening a screen takes a lot of stack in Intuition itself, and the CON:
| handler does it when a script prints during the boot and Workbench's
| screen is not there yet: 28 bytes of its 3200 were left with PrismD.
        LOWP OpenScreenTagList, 6000
        LOWP OpenScreen, 6000
        LOWP ScrollVPort
        LOWP WaitBOVP
        LOWP CloseWindow
        LOWP CloseScreen

| _inPatch counts the tasks inside a handler, so PrismD can wait for them
| before it quits (prismd.c ENTER/LEAVE); one instruction each way
| Little stack left (LOWSTACK, below): the handler runs on another one.
        .macro BODY name
        movem.l d0-d7/a0-a6,-(sp)
        move.l  sp,-(sp)
        addq.l  #1,_inPatch
        LOWSTACK 8f
        jsr     _h_\name
9:      subq.l  #1,_inPatch
        tst.l   d0
        beq.s   1f
| handled: the C code kept d2-d7/a2-a6, so only d0 (the result), d1, a0
| and a1 are read back - a memory read is the expensive part of a call.
| (The longword below the registers is the handler's argument.)
        move.l  4(sp),d0
        move.l  8(sp),d1
        movea.l 36(sp),a0
        movea.l 40(sp),a1
        lea     64(sp),sp
        rts
1:      addq.l  #4,sp
        movem.l (sp)+,d0-d7/a0-a6
        move.l  _o_\name,-(sp)
        rts
8:      pea     _h_\name
        jsr     _low_call
        addq.l  #4,sp
        bra.s   9b
        .endm

        .macro PATCH name
        .globl _stub_\name
_stub_\name:
        BODY \name
        .endm

| Most calls draw into bitmaps that aren't Prism's (every native screen).
| These variants look at the bitmap's flag byte first - Prism bitmaps have
| bit 7 (BMF_PRISM) set - and go straight to the original function without
| saving anything when it is clear. A set bit only means "ask the handler".

| RastPort in rp; tmp is any other address register
        .macro PATCH_RP name, rp, tmp
        .globl _stub_\name
_stub_\name:
        move.l  \tmp,-(sp)
        movea.l 4(\rp),\tmp
        btst    #7,4(\tmp)
        bne.s   2f
| ...or a planar bitmap whose first plane is not in chip RAM: the blitter
| can't draw there, the handler does it (render.c, "planar bitmaps outside
| chip RAM")
        movea.l 8(\tmp),\tmp
        cmpa.l  _chipTop,\tmp
        movea.l (sp)+,\tmp
        bcc.s   3f
        move.l  _o_\name,-(sp)
        rts
2:      movea.l (sp)+,\tmp
3:      BODY \name
        .endm

| BitMap in a0. NULL goes to the original without touching memory:
| FreeBitMap(NULL) is legal, and reading its flags at address 4 is an
| Enforcer/MuForce hit.
        .macro PATCH_BM name
        .globl _stub_\name
_stub_\name:
        tst.l   a0
        beq.s   2f
        btst    #7,4(a0)
        bne.s   3f
2:      move.l  _o_\name,-(sp)
        rts
3:      BODY \name
        .endm

| BltBitMap: source BitMap in a0, destination in a1
        .globl _stub_BltBitMap
_stub_BltBitMap:
        btst    #7,4(a0)
        bne.s   3f
        btst    #7,4(a1)
        bne.s   3f
        move.l  d0,-(sp)
        move.l  8(a0),d0                | either first plane above chip RAM?
        cmp.l   _chipTop,d0
        bcc.s   2f
        move.l  8(a1),d0
        cmp.l   _chipTop,d0
        bcc.s   2f
        move.l  (sp)+,d0
        move.l  _o_BltBitMap,-(sp)
        rts
2:      move.l  (sp)+,d0
3:      BODY BltBitMap

        PATCH_RP BltBitMapRastPort, a1, a0

| ClipBlit: source RastPort in a0, destination in a1. The handler is wanted
| when either side's bitmap is Prism's (PATCH_RP looked at the destination
| only, so a Prism window copied into a plain planar RastPort - an off-screen
| buffer - went to the ROM, which can't read Prism's pixels: pen 0 at 16
| bits), or when the destination's planes are above chip RAM.
        .globl _stub_ClipBlit
_stub_ClipBlit:
        move.l  a2,-(sp)
        movea.l 4(a1),a2                | destination rp->BitMap
        btst    #7,4(a2)
        bne.s   2f
        movea.l 4(a0),a2                | source rp->BitMap
        btst    #7,4(a2)
        bne.s   2f
        movea.l 4(a1),a2
        movea.l 8(a2),a2                | destination's first plane
        cmpa.l  _chipTop,a2
        movea.l (sp)+,a2
        bcc.s   3f
        move.l  _o_ClipBlit,-(sp)
        rts
2:      movea.l (sp)+,a2
3:      BODY ClipBlit

        PATCH_RP BltMaskBitMapRastPort, a1, a0
        PATCH_RP BltTemplate, a1, a0
        PATCH_RP BltPattern, a1, a0
        PATCH_RP RectFill, a1, a0
        PATCH_RP Text, a1, a0
        PATCH_RP Draw, a1, a0
        PATCH_RP PolyDraw, a1, a0
        PATCH_RP DrawEllipse, a1, a0
        PATCH_RP AreaEnd, a1, a0
| WritePixel(rp a1, x d0, y d1): the plain case goes to f_WritePixel(rp, x,
| y) with nothing but its arguments saved. It returns the result (0 or -1),
| or 2 for "not one of mine": then the full handler takes over.
        .globl _stub_WritePixel
_stub_WritePixel:
        move.l  a0,-(sp)
        movea.l 4(a1),a0
        btst    #7,4(a0)
        bne.s   3f
        movea.l 8(a0),a0                | planar, not in chip RAM: the handler
        cmpa.l  _chipTop,a0
        bcc.s   3f
        movea.l (sp)+,a0
        move.l  _o_WritePixel,-(sp)
        rts
3:      move.l  d1,-(sp)
        move.l  d0,-(sp)
        move.l  a1,-(sp)
        addq.l  #1,_inPatch
        jsr     _f_WritePixel
        subq.l  #1,_inPatch
        movea.l (sp)+,a1
        subq.l  #2,d0
        beq.s   4f
        addq.l  #2,d0
        addq.l  #4,sp
        move.l  (sp)+,d1
        movea.l (sp)+,a0
        rts
4:      move.l  (sp)+,d0
        move.l  (sp)+,d1
        movea.l (sp)+,a0
        BODY WritePixel
| ReadPixel(rp a1, x d0, y d1): the same short cut, f_ReadPixel returns the
| pen or -1, or -2 for "not one of mine"
        .globl _stub_ReadPixel
_stub_ReadPixel:
        move.l  a0,-(sp)
        movea.l 4(a1),a0
        btst    #7,4(a0)
        bne.s   3f
        movea.l 8(a0),a0
        cmpa.l  _chipTop,a0
        bcc.s   3f
        movea.l (sp)+,a0
        move.l  _o_ReadPixel,-(sp)
        rts
3:      move.l  d1,-(sp)
        move.l  d0,-(sp)
        move.l  a1,-(sp)
        addq.l  #1,_inPatch
        jsr     _f_ReadPixel
        subq.l  #1,_inPatch
        movea.l (sp)+,a1
        addq.l  #2,d0
        beq.s   4f
        subq.l  #2,d0
        addq.l  #4,sp
        move.l  (sp)+,d1
        movea.l (sp)+,a0
        rts
4:      move.l  (sp)+,d0
        move.l  (sp)+,d1
        movea.l (sp)+,a0
        BODY ReadPixel
        PATCH_RP SetRast, a1, a0
        PATCH_RP ScrollRaster, a1, a0
        PATCH_RP ScrollRasterBF, a1, a0
        PATCH_RP EraseRect, a1, a0
        PATCH_RP DrawGList, a1, a0
        PATCH_RP RemIBob, a1, a0
        PATCH AllocBitMap
        PATCH BitMapScale
        PATCH_BM FreeBitMap
        PATCH_BM GetBitMapAttr
        PATCH_RP WriteChunkyPixels, a0, a1
        PATCH_RP WritePixelArray8, a0, a1
        PATCH_RP ReadPixelArray8, a0, a1
        PATCH_RP WritePixelLine8, a0, a1
        PATCH_RP ReadPixelLine8, a0, a1

        PATCH SetRGB32CM
        PATCH ObtainPen
        PATCH ObtainBestPenA
        PATCH MoveSprite
        PATCH ChangeSprite
        PATCH ChangeExtSpriteA
        PATCH ChangeVPBitMap
        PATCH CoerceMode

| text_gather8(cd, off, dst, count, mod): h_Text's template for a string in
| an 8x8 font (render.c text_fixed8). Character i's eight glyph rows, at
| cd + off[i] and mod bytes apart, go down column i of dst, whose rows are
| count bytes apart. In assembly because the compiler's code for this loop
| changed with every change near it - row pointers kept on the stack, or
| reloaded for each store - and plain topaz text lost 3 to 9% on the 68030
| three times over (2026-10-14, 1.5 beta 8, 2026-12-18). Here nothing but
| the glyph and the template is read or written in the loop. The next
| character's offset is loaded before this character's rows are copied
| (a 68060 stalls when an index is loaded just before its use), so one
| word past off[count - 1] is read: the caller's table has room for it.
| count is 1..256; needs the 68020's scaled index.
        .globl  _text_gather8
_text_gather8:
        movem.l d2-d3/a2-a5,-(sp)
        move.l  28(sp),a5               | cd
        move.l  32(sp),a1               | off
        move.l  36(sp),a2               | dst: rows 0, 1, 2
        move.l  40(sp),d2               | count
        move.l  44(sp),d1               | mod
        lea     (a2,d2.l*2),a3
        adda.l  d2,a3                   | rows 3, 4, 5
        lea     (a3,d2.l*2),a4
        adda.l  d2,a4                   | rows 6, 7
        move.l  d2,d0
        subq.w  #1,d0
        move.w  (a1)+,d3
1:      lea     (a5,d3.w),a0
        move.w  (a1)+,d3
        move.b  (a0),(a2)
        adda.l  d1,a0
        move.b  (a0),(a2,d2.l)
        adda.l  d1,a0
        move.b  (a0),(a2,d2.l*2)
        adda.l  d1,a0
        move.b  (a0),(a3)
        adda.l  d1,a0
        move.b  (a0),(a3,d2.l)
        adda.l  d1,a0
        move.b  (a0),(a3,d2.l*2)
        adda.l  d1,a0
        move.b  (a0),(a4)
        move.b  (a0,d1.l),(a4,d2.l)
        addq.l  #1,a2
        addq.l  #1,a3
        addq.l  #1,a4
        dbra    d0,1b
        movem.l (sp)+,d2-d3/a2-a5
        rts

| LONG call_regs(APTR fn, struct Regs *r): call fn with every register
| loaded from *r (the original function, from a handler that wants to run
| it first and act afterwards); its d0 goes back into r->d[0] and is
| returned.
        .globl _call_regs
_call_regs:
        movem.l d2-d7/a2-a6,-(sp)
        move.l  48(sp),a1
        move.l  52(sp),a0
        move.l  a0,-(sp)
        pea     1f(pc)
        move.l  a1,-(sp)
        movem.l (a0),d0-d7/a0-a6
        rts
1:      move.l  (sp)+,a1
        move.l  d0,(a1)
        movem.l (sp)+,d2-d7/a2-a6
        rts

| the end of LOWSTACK's list: after the last use of it
        .data
        .long   0
        .text
