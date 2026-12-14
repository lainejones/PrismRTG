#ifndef PRISM_COPYROW_H
#define PRISM_COPYROW_H
/* copy_row: n bytes from s to d, for rows written into VRAM.
 *
 * Kickstart's CopyMem copies byte by byte when source and destination
 * differ in their low address bits: an even-aligned array row written to
 * an odd x on the screen. On a Zorro II card every byte is then a bus
 * cycle of its own, twice the cycles of word writes (WritePixelArray8 at
 * an odd x took 2.1 times as long as at an even x, Amiberry, cycle-exact
 * 68030, Kickstart 3.2). The 68020 and later read longwords at any
 * address, so align the destination and copy longwords from wherever the
 * source is. Equal alignments, short rows and 68000 builds keep CopyMem. */
#include <exec/types.h>
#include <proto/exec.h>

typedef ULONG __attribute__((may_alias)) copyrow_long;

static inline void copy_row(const UBYTE *s, UBYTE *d, ULONG n)
{
#if defined(__mc68020__) || defined(__mc68030__) || defined(__mc68040__) || defined(__mc68060__)
    if (n >= 16 && (((ULONG)s ^ (ULONG)d) & 3)) {
        copyrow_long *dl;
        const copyrow_long *sl;
        ULONG k;
        while ((ULONG)d & 3) { *d++ = *s++; n--; }
        dl = (copyrow_long *)d;
        sl = (const copyrow_long *)s;
        for (k = n >> 2; k; k--)
            *dl++ = *sl++;
        d = (UBYTE *)dl;
        s = (const UBYTE *)sl;
        for (n &= 3; n; n--)
            *d++ = *s++;
        return;
    }
#endif
    CopyMem((APTR)s, d, n);
}
#endif
