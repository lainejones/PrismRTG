/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones
 * stackmark - how deep each task's stack gets, tasks that have ended too.
 *
 *   Run <NIL: >NIL: stackmark   fill every new task's stack with a pattern and
 *                           keep the deepest use when a task ends; Ctrl-C
 *                           to stop
 *   stackmark SHOW          the table: size, deepest use, bytes left
 *   stackmark CON=16384     stack size for the CON: and RAW: handlers' next start
 *
 *   stackmark FILL=CON      fill the free part of this running task's stack too
 *   stackmark LEFT=CON      what that has left of it now; works on its own
 *
 * "left 0" means the pattern's last longword is gone: the stack was full or ran
 * over. LEFT= also lists the ranges written, counted from the bottom.
 */
#include <exec/exec.h>
#include <exec/execbase.h>
#include <dos/dosextens.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAT   0x53544b21UL
#define SWAPPED 0xbad1bad3UL    /* exec's StackSwap leaves this at the bottom of the old stack */
#define NREC  200
#define NAME  "stackmark.sem"

struct Rec { char name[28]; ULONG size, used, count; };
struct Pub { struct SignalSemaphore sem; ULONG n; struct Rec r[NREC]; char nm[16]; };

struct Pub *pub;
APTR o_AddTask, o_RemTask;

static void fill(struct Task *t, ULONG top)
{
    ULONG *p = (ULONG *)(((ULONG)t->tc_SPLower + 3) & ~3);
    if (!t->tc_SPLower || top <= (ULONG)p || top > (ULONG)t->tc_SPUpper)
        return;
    while ((ULONG)p + 4 <= top)
        *p++ = PAT;
}

static ULONG left(struct Task *t)
{
    ULONG *p = (ULONG *)(((ULONG)t->tc_SPLower + 3) & ~3), n = 0;
    if (*p == SWAPPED && p[1] == PAT) { p++; n = 4; }
    while ((ULONG)p < (ULONG)t->tc_SPUpper && *p == PAT) { p++; n += 4; }
    return n;
}

/* started before stackmark: nothing was filled in, nothing to say */
static BOOL filled(struct Task *t)
{
    ULONG *p = (ULONG *)t->tc_SPLower, n = 0;
    for (; (ULONG)p < (ULONG)t->tc_SPUpper; p++)
        if (*p == PAT && ++n == 4)
            return TRUE;
    return FALSE;
}

static const char *tname(struct Task *t)
{
    struct Process *p = (struct Process *)t;
    struct CommandLineInterface *c;
    if (t->tc_Node.ln_Type == NT_PROCESS && p->pr_CLI) {
        c = BADDR(p->pr_CLI);
        if (c->cli_CommandName) {
            static char b[28];
            UBYTE *s = BADDR(c->cli_CommandName);
            int n = s[0] > 27 ? 27 : s[0];
            memcpy(b, s + 1, n); b[n] = 0;
            if (n) return b;
        }
    }
    return t->tc_Node.ln_Name ? t->tc_Node.ln_Name : "?";
}

void c_add(struct Task *t)
{
    if (t->tc_SPReg)
        fill(t, (ULONG)t->tc_SPReg - 16);
}

static void note(struct Task *t)
{
    ULONG size = (ULONG)t->tc_SPUpper - (ULONG)t->tc_SPLower, l, i;
    const char *n = tname(t);
    if (!t->tc_SPLower || size > 0x1000000) return;
    if (!(l = left(t)) && !filled(t)) return;
    for (i = 0; i < pub->n; i++)
        if (pub->r[i].size == size && !strncmp(pub->r[i].name, n, 27))
            break;
    if (i == NREC) return;
    if (i == pub->n) {
        strncpy(pub->r[i].name, n, 27);
        pub->r[i].size = size;
        pub->n++;
    }
    pub->r[i].count++;
    if (size - l > pub->r[i].used) pub->r[i].used = size - l;
}

void c_rem(struct Task *t)
{
    Forbid();
    note(t ? t : SysBase->ThisTask);
    Permit();
}

extern void s_add(void), s_rem(void);
asm("	.text\n	.even\n"
"_s_add:	movem.l d0-d1/a0-a1/a6,-(sp)\n	move.l a1,-(sp)\n	jsr _c_add\n	addq.l #4,sp\n"
"	movem.l (sp)+,d0-d1/a0-a1/a6\n	move.l _o_AddTask,-(sp)\n	rts\n"
"_s_rem:	movem.l d0-d1/a0-a1/a6,-(sp)\n	move.l a1,-(sp)\n	jsr _c_rem\n	addq.l #4,sp\n"
"	movem.l (sp)+,d0-d1/a0-a1/a6\n	move.l _o_RemTask,-(sp)\n	rts\n");

static void each(void (*f)(struct Task *))
{
    struct List *ls[2]; int i; struct Node *n;
    ls[0] = &SysBase->TaskReady; ls[1] = &SysBase->TaskWait;
    for (i = 0; i < 2; i++)
        for (n = ls[i]->lh_Head; n->ln_Succ; n = n->ln_Succ)
            f((struct Task *)n);
}

static const char *want;
static ULONG hits, lsize[8], lleft[8], lpat[8];
static UBYTE map[8][16384 / 4 + 1];        /* 1: longword written, from the bottom up */

/* a waiting task's registers lie above tc_SPReg; a margin all the same */
static void fillnamed(struct Task *t)
{
    if (t->tc_SPReg && t->tc_Node.ln_Name && !strcmp(t->tc_Node.ln_Name, want)) {
        fill(t, (ULONG)t->tc_SPReg - 64);
        hits++;
    }
}

static void leftnamed(struct Task *t)
{
    ULONG *p;
    if (hits < 8 && t->tc_Node.ln_Name && !strcmp(t->tc_Node.ln_Name, want)) {
        lsize[hits] = (ULONG)t->tc_SPUpper - (ULONG)t->tc_SPLower;
        for (p = (ULONG *)(((ULONG)t->tc_SPLower + 3) & ~3); (ULONG)p < (ULONG)t->tc_SPUpper; p++)
            if (*p == PAT)
                lpat[hits] += 4;
            else if (*p != SWAPPED && p - (ULONG *)t->tc_SPLower < 16384 / 4)
                map[hits][p - (ULONG *)t->tc_SPLower] = 1;
        lleft[hits++] = left(t);
    }
}

int main(int argc, char **argv)
{
    ULONG i;
    if (argc > 1 && !strncmp(argv[1], "FILL=", 5)) {
        want = argv[1] + 5;
        Disable(); each(fillnamed); Enable();
        printf("%ld filled\n", (long)hits);
        return 0;
    }
    if (argc > 1 && !strncmp(argv[1], "LEFT=", 5)) {
        want = argv[1] + 5;
        Disable(); each(leftnamed); Enable();
        for (i = 0; i < hits; i++) {
            ULONG a = 0, b, n = lsize[i] > 16384 ? 4096 : lsize[i] / 4;
            printf("%s size %ld left %ld (untouched in all: %ld)\n", want, (long)lsize[i], (long)lleft[i], (long)lpat[i]);
            for (; a < n; a = b + 1) {               /* what was written */
                while (a < n && !map[i][a]) a++;
                for (b = a; b < n && map[i][b]; b++) ;
                if (a < n) printf(" %ld-%ld", (long)a * 4, (long)b * 4 - 1);
            }
            printf("\n");
        }
        return 0;
    }
    if (argc > 1 && !strncmp(argv[1], "CON=", 4)) {
        struct DosList *d = LockDosList(LDF_DEVICES | LDF_READ);
        while ((d = NextDosEntry(d, LDF_DEVICES))) {
            char *s = (char *)BADDR(d->dol_Name) + 1;
            if (!strncmp(s, "CON", 3) || !strncmp(s, "RAW", 3)) {
                printf("%.3s: %ld", s, (long)d->dol_misc.dol_handler.dol_StackSize);
                if (atoi(argv[1] + 4))
                    d->dol_misc.dol_handler.dol_StackSize = atoi(argv[1] + 4);
                printf(" -> %ld\n", (long)d->dol_misc.dol_handler.dol_StackSize);
            }
        }
        UnLockDosList(LDF_DEVICES | LDF_READ);
        return 0;
    }
    if (argc > 1) {
        static struct Rec copy[NREC]; ULONG n;
        Forbid();
        if (!(pub = (struct Pub *)FindSemaphore((STRPTR)NAME))) { Permit(); printf("not running\n"); return 5; }
        Disable(); each(note); Enable();
        n = pub->n; memcpy(copy, pub->r, sizeof(copy));
        Permit();
        for (i = 0; i < n; i++)
            printf("%-28s size %6ld used %6ld left %6ld\n", copy[i].name, (long)copy[i].size, (long)copy[i].used, (long)(copy[i].size - copy[i].used));
        return 0;
    }
    if (!(pub = AllocMem(sizeof(*pub), MEMF_PUBLIC | MEMF_CLEAR))) return 20;
    strcpy(pub->nm, NAME);
    pub->sem.ss_Link.ln_Name = pub->nm;
    AddSemaphore(&pub->sem);
    Forbid();
    o_AddTask = SetFunction((struct Library *)SysBase, -282, (APTR)s_add);
    o_RemTask = SetFunction((struct Library *)SysBase, -288, (APTR)s_rem);
    CacheClearU();
    Permit();
    Wait(SIGBREAKF_CTRL_C);
    Forbid();
    SetFunction((struct Library *)SysBase, -282, o_AddTask);
    SetFunction((struct Library *)SysBase, -288, o_RemTask);
    RemSemaphore(&pub->sem);
    Permit();
    Delay(25);
    FreeMem(pub, sizeof(*pub));
    return 0;
}
