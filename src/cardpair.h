/* cardpair.h - which memory node belongs to a card's registers node
 *
 * A card with two autoconfig nodes (the Picasso II: VRAM 2167/11 and
 * registers 2167/12) has them configured one after the other, so the
 * expansion list holds each card's two nodes side by side: VRAM 0,
 * registers 0, VRAM 1, registers 1. Looking only at the neighbours of a
 * registers node is not enough with two such cards: registers 0 sit
 * between VRAM 0 and VRAM 1, and taking the next node first gave both
 * boards card 1's VRAM (2026-12-09, seen once WinUAE 6.1 emulated two
 * Picasso IIs as two separate chips).
 *
 * So the nodes are paired in list order: the first node of the two kinds
 * opens a pair and the next node of the other kind closes it, whichever
 * kind a card puts first. Other nodes in between (the Picasso IV's second
 * memory board in Zorro II mode) are passed over. A memory node that did
 * not fit (CDF_SHUTUP) is no card memory: NULL then.
 */
#ifndef PRISM_CARDPAIR_H
#define PRISM_CARDPAIR_H

#include <exec/types.h>
#include <libraries/configvars.h>

static struct ConfigDev *card_mem_node(struct ConfigDev *regs, UWORD mfr, UBYTE memProd)
{
    UBYTE regProd = regs->cd_Rom.er_Product;
    struct ConfigDev *cd = regs, *open = NULL;

    /* back to the first node of the list (the head's ln_Pred is NULL) */
    while (cd->cd_Node.ln_Pred && cd->cd_Node.ln_Pred->ln_Pred)
        cd = (struct ConfigDev *)cd->cd_Node.ln_Pred;
    for (; cd->cd_Node.ln_Succ; cd = (struct ConfigDev *)cd->cd_Node.ln_Succ) {
        UBYTE p = cd->cd_Rom.er_Product;
        if (cd->cd_Rom.er_Manufacturer != mfr || (p != memProd && p != regProd))
            continue;
        if (!open || open->cd_Rom.er_Product == p) {
            open = cd;              /* a new pair (one of a kind left alone) */
            continue;
        }
        if (open == regs || cd == regs) {
            struct ConfigDev *mem = open == regs ? cd : open;
            return (mem->cd_Flags & CDF_SHUTUP) ? NULL : mem;
        }
        open = NULL;
    }
    return NULL;
}

#endif
