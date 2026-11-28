/*
 * huffman.h - the classic Huffman algorithm, made production-ready.
 *
 *  1. huf_tree_build   : textbook algorithm - a min-heap repeatedly joins the
 *                        two lightest nodes (exactly the "joining table" from
 *                        the DSA syllabus).
 *  2. huf_build_lengths: turns tree depths into code lengths, limited to
 *                        HUF_MAXBITS so that decoding can use one small table.
 *  3. huf_assign_codes : canonical codes - only the lengths need to be stored.
 *  4. huf_build_dtable : 2^11-entry lookup table, one lookup per symbol.
 */
#ifndef PHX_HUFFMAN_H
#define PHX_HUFFMAN_H

#include <stdint.h>

#include "bitio.h"

#ifndef HUF_MAXBITS
#define HUF_MAXBITS 11                  /* longest code we allow            */
#endif
#define HUF_TSIZE   (1 << HUF_MAXBITS)  /* decode table entries (2048)      */

/* ---- 1. the textbook tree (also used by explain/exam mode) ---- */
typedef struct {
    int       n;        /* number of leaves (symbols)                       */
    int       count;    /* number of nodes = 2n - 1                         */
    uint64_t *w;        /* weight of every node                             */
    int      *left;     /* child ids, -1 for leaves                         */
    int      *right;
    int       root;
} huf_tree;

/* Leaves are nodes 0..n-1 (in input order). Merge number k creates node
 * n+k with left = the lighter node. Ties are broken by node id, so older
 * nodes (and original symbols) are picked first - same as the class notes. */
void huf_tree_build(const uint64_t *weights, int n, huf_tree *t);
void huf_tree_free(huf_tree *t);
void huf_tree_depths(const huf_tree *t, int *depth);   /* depth of every node */

/* ---- 2-4. codes for the compressor ---- */
typedef struct {
    uint8_t  len[256];  /* code length per byte value, 0 = not used */
    uint16_t code[256]; /* canonical code, written MSB first         */
} huf_code;

typedef struct {
    uint16_t e[HUF_TSIZE]; /* (length << 8) | symbol, 0 means "invalid code" */
} huf_dtable;

void     huf_build_lengths(const uint32_t counts[256], uint8_t len[256]);
void     huf_assign_codes(huf_code *c);                       /* uses c->len */
int      huf_build_dtable(const uint8_t len[256], huf_dtable *t); /* 0 = ok  */
uint64_t huf_data_bits(const uint32_t counts[256], const uint8_t len[256]);

/* Compact storage of a code-length table: number of symbols, then for each
 * used symbol an Elias-gamma gap and a 4-bit length. */
uint32_t huf_table_bits(const uint8_t len[256]);
void     huf_write_table(bitwriter *w, const uint8_t len[256]);
int      huf_read_table(bitreader *r, uint8_t len[256]);      /* 0 = ok */

#endif
