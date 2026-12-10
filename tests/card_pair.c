/* card_pair.c - a two-node card's memory node is its own (cardpair.h)
 *
 * Two Picasso IIs are configured VRAM 0, registers 0, VRAM 1, registers 1:
 * each registers node must get the VRAM node configured with it. Before the
 * fix both got VRAM 1 (the node after registers 0 was tried first). */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <exec/lists.h>
#include "../src/cardpair.h"

#define MAXN 8
static struct List list;
static struct ConfigDev node[MAXN];
static int count;

static void start(void)
{
    memset(node, 0, sizeof node);
    count = 0;
    list.lh_Head = (struct Node *)&list.lh_Tail;
    list.lh_Tail = NULL;
    list.lh_TailPred = (struct Node *)&list.lh_Head;
}

static struct ConfigDev *add(UWORD mfr, UBYTE prod, UBYTE flags)
{
    struct ConfigDev *cd = &node[count++];
    struct Node *n = &cd->cd_Node, *last = list.lh_TailPred;
    cd->cd_Rom.er_Manufacturer = mfr;
    cd->cd_Rom.er_Product = prod;
    cd->cd_Flags = flags;
    n->ln_Pred = last;
    n->ln_Succ = (struct Node *)&list.lh_Tail;
    last->ln_Succ = n;
    list.lh_TailPred = n;
    return cd;
}

int main(void)
{
    struct ConfigDev *m0, *r0, *m1, *r1, *m2, *r2;

    /* two Picasso IIs, memory first (as WinUAE and the card configure them) */
    start();
    add(2011, 82, 0);
    m0 = add(2167, 11, 0); r0 = add(2167, 12, 0);
    m1 = add(2167, 11, 0); r1 = add(2167, 12, 0);
    add(2011, 83, 0);
    assert(card_mem_node(r0, 2167, 11) == m0);
    assert(card_mem_node(r1, 2167, 11) == m1);

    /* registers first */
    start();
    r0 = add(2167, 12, 0); m0 = add(2167, 11, 0);
    r1 = add(2167, 12, 0); m1 = add(2167, 11, 0);
    assert(card_mem_node(r0, 2167, 11) == m0);
    assert(card_mem_node(r1, 2167, 11) == m1);

    /* one card, its nodes apart from the list's ends */
    start();
    m0 = add(2167, 11, 0); r0 = add(2167, 12, 0);
    assert(card_mem_node(r0, 2167, 11) == m0);

    /* a card whose memory did not fit, then a working one */
    start();
    m0 = add(2167, 11, CDF_SHUTUP); r0 = add(2167, 12, 0);
    m1 = add(2167, 11, 0); r1 = add(2167, 12, 0);
    assert(card_mem_node(r0, 2167, 11) == NULL);
    assert(card_mem_node(r1, 2167, 11) == m1);

    /* GBAPII++ (16/17) beside a Picasso II (11/12) */
    start();
    m0 = add(2167, 16, 0); r0 = add(2167, 17, 0);
    m1 = add(2167, 11, 0); r1 = add(2167, 12, 0);
    assert(card_mem_node(r0, 2167, 16) == m0);
    assert(card_mem_node(r1, 2167, 11) == m1);

    /* Picasso IV in Zorro II mode: memory 21, memory 22, registers 23 */
    start();
    m0 = add(2167, 21, 0); add(2167, 22, 0); r0 = add(2167, 23, 0);
    assert(card_mem_node(r0, 2167, 21) == m0);

    /* three of a kind */
    start();
    m0 = add(2167, 11, 0); r0 = add(2167, 12, 0);
    m1 = add(2167, 11, 0); r1 = add(2167, 12, 0);
    m2 = add(2167, 11, 0); r2 = add(2167, 12, 0);
    assert(card_mem_node(r0, 2167, 11) == m0);
    assert(card_mem_node(r1, 2167, 11) == m1);
    assert(card_mem_node(r2, 2167, 11) == m2);

    printf("two-node cards get their own memory node passed\n");
    return 0;
}
