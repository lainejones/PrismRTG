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
 * source is.
 *
 * And no CopyMem at all on those CPUs (2026-12-12): on an A2000 Kickstart
 * runs from the 16-bit ROM, and the 68030's 256-byte instruction cache
 * does not keep CopyMem's setup from one row to the next while the
 * caller's own loop runs (WritePixelArray8 cost 13 us a row more than the
 * same rows copied by CopyMem in a tight loop; drawprobe on the A2000).
 * This loop is as fast as CopyMem into a card (10,000 bytes: 3,292 against
 * 3,309 us on the A2000) and stays in the cache with its caller. 68000
 * builds keep CopyMem. */
#include <exec/types.h>
#include <proto/exec.h>

typedef ULONG __attribute__((may_alias)) copyrow_long;
typedef UWORD __attribute__((may_alias)) copyrow_word;

static inline void copy_row(const UBYTE *s, UBYTE *d, ULONG n)
{
#if defined(__mc68020__) || defined(__mc68030__) || defined(__mc68040__) || defined(__mc68060__)
    copyrow_long *dl;
    const copyrow_long *sl;
    ULONG k;
    if (n >= 4) {
        /* the head to a longword boundary in at most a byte and a word:
         * each write is a bus cycle of its own on the card */
        if ((ULONG)d & 1) { *d++ = *s++; n--; }
        if ((ULONG)d & 2) { *(copyrow_word *)d = *(const copyrow_word *)s; d += 2; s += 2; n -= 2; }
    }
    dl = (copyrow_long *)d;
    sl = (const copyrow_long *)s;
    for (k = n >> 2; k; k--)
        *dl++ = *sl++;
    d = (UBYTE *)dl;
    s = (const UBYTE *)sl;
    if (n & 2) { *(copyrow_word *)d = *(const copyrow_word *)s; d += 2; s += 2; }
    if (n & 1) *d = *s;
#else
    CopyMem((APTR)s, d, n);
#endif
}
#endif
