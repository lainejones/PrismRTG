/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright (C) 2026 Laine Jones */
/*
 * mmulib.h - the calls of MMULib's mmu.library that the board drivers use
 * (minimig_mmu.h, drv_zz9000.c). Include after the other headers; open
 * mm_MMUBase before the calls.
 */
#ifndef MMULIB_H
#define MMULIB_H

#include <exec/types.h>
#include <exec/libraries.h>
#include <utility/tagitem.h>
#include <proto/exec.h>

/* mmu.library's interface, declared here so that the build needs no MMULib
 * SDK: the seven calls used (library vector offsets from its mmu.fd) and
 * the page properties (MAPP_* in its mmu/context.h), under names of our
 * own so that an installed SDK cannot clash with them. */
struct MMUContext;

#define MM_MAPP_WRITEPROTECTED  (1UL << 2)
#define MM_MAPP_CACHEINHIBIT    (1UL << 6)
#define MM_MAPP_SUPERVISORONLY  (1UL << 7)
#define MM_MAPP_BLANK           (1UL << 11)
#define MM_MAPP_COPYBACK        (1UL << 13)
#define MM_MAPP_INVALID         (1UL << 14)
#define MM_MAPP_REMAPPED        (1UL << 15)
#define MM_MAPP_SWAPPED         (1UL << 16)
#define MM_MAPP_ROM             (1UL << 17)
#define MM_MAPP_IMPRECISE       (1UL << 21)
#define MM_MAPP_INDIRECT        (1UL << 22)
#define MM_MAPP_BUNDLED         (1UL << 23)
#define MM_MAPP_NONSERIALIZED   (1UL << 29)
#define MM_MAPP_IO              (1UL << 30)

static struct Library *mm_MMUBase;

/* d0, d1, a0, a1 (and fp0, fp1 with an FPU) are scratch across a library
 * call; plain jsr, so the same on the 68020 to the 68060 */
#ifdef __HAVE_68881__
#define MM_MMU_CLOBBER "fp0", "fp1", "cc", "memory"
#else
#define MM_MMU_CLOBBER "cc", "memory"
#endif

static struct MMUContext *mm_DefaultContext(void)
{
    register ULONG d0 __asm("d0");
    register ULONG d1 __asm("d1");
    register APTR a0 __asm("a0");
    register APTR a1 __asm("a1");
    register struct Library *a6 __asm("a6") = mm_MMUBase;
    __asm volatile ("jsr %%a6@(-150:W)" : "=r"(d0), "=r"(d1), "=r"(a0), "=r"(a1)
                    : "r"(a6) : MM_MMU_CLOBBER);
    return (struct MMUContext *)d0;
}

static struct MMUContext *mm_SuperContext(struct MMUContext *ctx)
{
    register ULONG d0 __asm("d0");
    register ULONG d1 __asm("d1");
    register APTR a0 __asm("a0") = ctx;
    register APTR a1 __asm("a1");
    register struct Library *a6 __asm("a6") = mm_MMUBase;
    __asm volatile ("jsr %%a6@(-144:W)" : "=r"(d0), "=r"(d1), "+r"(a0), "=r"(a1)
                    : "r"(a6) : MM_MMU_CLOBBER);
    return (struct MMUContext *)d0;
}

static void mm_LockMMUContext(struct MMUContext *ctx)
{
    register ULONG d0 __asm("d0");
    register ULONG d1 __asm("d1");
    register APTR a0 __asm("a0") = ctx;
    register APTR a1 __asm("a1");
    register struct Library *a6 __asm("a6") = mm_MMUBase;
    __asm volatile ("jsr %%a6@(-72:W)" : "=r"(d0), "=r"(d1), "+r"(a0), "=r"(a1)
                    : "r"(a6) : MM_MMU_CLOBBER);
}

static void mm_UnlockMMUContext(struct MMUContext *ctx)
{
    register ULONG d0 __asm("d0");
    register ULONG d1 __asm("d1");
    register APTR a0 __asm("a0") = ctx;
    register APTR a1 __asm("a1");
    register struct Library *a6 __asm("a6") = mm_MMUBase;
    __asm volatile ("jsr %%a6@(-78:W)" : "=r"(d0), "=r"(d1), "+r"(a0), "=r"(a1)
                    : "r"(a6) : MM_MMU_CLOBBER);
}

static ULONG mm_GetPropertiesA(struct MMUContext *ctx, ULONG lower, struct TagItem *tags)
{
    register ULONG d0 __asm("d0");
    register ULONG d1 __asm("d1");
    register APTR a0 __asm("a0") = ctx;
    register ULONG a1 __asm("a1") = lower;
    register struct TagItem *a2 __asm("a2") = tags;
    register struct Library *a6 __asm("a6") = mm_MMUBase;
    __asm volatile ("jsr %%a6@(-90:W)" : "=r"(d0), "=r"(d1), "+r"(a0), "+r"(a1)
                    : "r"(a2), "r"(a6) : MM_MMU_CLOBBER);
    return d0;
}

static ULONG mm_SetPropertiesA(struct MMUContext *ctx, ULONG flags, ULONG mask,
                               ULONG lower, ULONG size, struct TagItem *tags)
{
    register ULONG d0 __asm("d0") = size;
    register ULONG d1 __asm("d1") = flags;
    register ULONG d2 __asm("d2") = mask;
    register APTR a0 __asm("a0") = ctx;
    register ULONG a1 __asm("a1") = lower;
    register struct TagItem *a2 __asm("a2") = tags;
    register struct Library *a6 __asm("a6") = mm_MMUBase;
    __asm volatile ("jsr %%a6@(-84:W)" : "+r"(d0), "+r"(d1), "+r"(a0), "+r"(a1)
                    : "r"(d2), "r"(a2), "r"(a6) : MM_MMU_CLOBBER);
    return d0;
}

/* ctxs: a NULL-terminated array of contexts */
static ULONG mm_RebuildTreesA(struct MMUContext **ctxs)
{
    register ULONG d0 __asm("d0");
    register ULONG d1 __asm("d1");
    register APTR a0 __asm("a0") = ctxs;
    register APTR a1 __asm("a1");
    register struct Library *a6 __asm("a6") = mm_MMUBase;
    __asm volatile ("jsr %%a6@(-360:W)" : "=r"(d0), "=r"(d1), "+r"(a0), "=r"(a1)
                    : "r"(a6) : MM_MMU_CLOBBER);
    return d0;
}

/* what makes a page unusable for the hardware behind it */
#define MM_MMU_BAD (MM_MAPP_BLANK | MM_MAPP_INVALID | MM_MAPP_SWAPPED | \
                    MM_MAPP_SUPERVISORONLY | MM_MAPP_REMAPPED | MM_MAPP_BUNDLED | \
                    MM_MAPP_INDIRECT | MM_MAPP_ROM | MM_MAPP_WRITEPROTECTED | \
                    MM_MAPP_COPYBACK)

#endif
