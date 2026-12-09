/* SPDX-License-Identifier: GPL-3.0-only */
/* ZZ9000 probe by firmware version (drv_zz9000.c): BlitterStudio 2.x as
 * before, XACP-ZZ9000 (MNT's 1.x line, 1.19 and up, #63) taken with the
 * pre-2.9 layout and no overlay, DPMS or gamma, older 1.x refused. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../src/drv_zz9000.c"
struct ExpansionBase *ExpansionBase=NULL; /* not common: keeps libnix from auto-opening it */

static struct ConfigDev cd;
static UWORD regs[0x1000];            /* the card's first 8 KB of registers */

struct ConfigDev *driver_find(struct ConfigDev *after, ULONG mfr, ULONG prod)
{
    (void)after;(void)mfr;
    return prod == ZZ_PROD_Z3 ? &cd : NULL;
}

static BOOL probe(UWORD fw, struct PrismBoard *b)
{
    memset(regs, 0, sizeof regs);     /* XACP reads its unused registers as 0 */
    memset(b, 0, sizeof *b);
    memset(&zzpriv, 0, sizeof zzpriv);
    regs[REG_FW_VERSION / 2] = fw;
    cd.cd_BoardAddr = regs;
    cd.cd_BoardSize = 0x4000000;
    return ZZ9000_Probe(b);
}

int main(void)
{
    struct PrismBoard b;

    /* XACP XX19f reports 1.19 */
    assert(probe(0x0113, &b));
    assert(strstr(b.name, "XACP"));
    assert(b.vramSize == VRAM_LIMIT - P2D_BLOCK);            /* below the capture buffer */
    assert(zzpriv.capOffset == CAPTURE_OFF_OLD);             /* 800x600 capture, no origin bit */
    assert(!zzpriv.customCaps && !zzpriv.p2dMask);
    assert(zzpriv.stageMax == TEMPLATE_MAX);
    assert(!b.overlaySet && !b.overlayOff);                  /* card features 0-2 only */
    assert(!b.setPower);                                     /* no DPMS */
    assert(!b.setGamma(&b, 120));                            /* no config key 40: 0x64 never written */
    assert(!zzpriv.gammaWant);                               /* ... so setSwitch never writes it */
    assert(regs[REG_GAMMA / 2] == 0);
    assert(b.fillRect && b.copyRect && b.expandRect);       /* the 1.x blitter ops */

    /* a later XACP, 1.x */
    assert(probe(0x0120, &b));

    /* MNT's own 1.x below 1.19, a dead bus: refused */
    assert(!probe(0x010d, &b));
    assert(!probe(0x0000, &b));
    assert(!probe(0xffff, &b));

    /* BlitterStudio 2.x: as before */
    assert(probe(0x0200, &b));
    assert(!strstr(b.name, "XACP"));
    assert(b.overlaySet && b.overlayOff && !b.setPower);
    assert(probe(0x0209, &b));
    assert(b.overlaySet && b.setPower);
    assert(b.vramSize == GFXDATA_OFFSET - VRAM_OFFSET - P2D_BLOCK);

    printf("zz9000_xacp: ok\n");
    return 0;
}
