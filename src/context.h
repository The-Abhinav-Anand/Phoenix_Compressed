/*
 * context.h - Phoenix's context-aware Huffman model (the main compression idea).
 *
 * Classic Huffman uses ONE codebook for the whole block, so it can never beat
 * the order-0 entropy H(X). But data is not random: after 'q' comes 'u', in an
 * RGB image a byte looks like the byte 3 positions earlier, and so on.
 *
 * Phoenix therefore:
 *   1. picks a context distance d (1 = previous byte, 3 = previous pixel ...)
 *      by measuring which earlier byte predicts the next byte best;
 *   2. groups the 256 possible context values into at most 64 clusters
 *      ("codebooks") with a greedy merge driven by a priority queue - merging
 *      two clusters saves a table but costs some bits, we merge when it pays;
 *   3. polishes the grouping with exact Huffman code lengths (k-means style).
 * The decoder only needs d, the 256-entry context map and the code tables.
 */
#ifndef PHX_CONTEXT_H
#define PHX_CONTEXT_H

#include <stddef.h>
#include <stdint.h>

#ifndef CTX_K_BITS
#define CTX_K_BITS   6    /* bits used to store (k - 1)        */
#endif
#define CTX_MAX_K    (1 << CTX_K_BITS) /* most codebooks per block */
#define CTX_MAX_DIST 255  /* largest context distance we store */

/* Blocks are split into 16 KB segments that can be decoded on their own, so
 * damage inside a block only loses the segments it touches. The context
 * never reaches back across a segment start (it is 0 there instead). */
#define SEG_LOG2 14
#define SEG_SIZE ((size_t)1 << SEG_LOG2)
#define SEG_MASK (SEG_SIZE - 1)
#define CTX_AT(x, i, d) ((((i) & SEG_MASK) >= (size_t)(d)) ? (x)[(i) - (size_t)(d)] : 0)

typedef struct {
    int      dist;                     /* context = byte `dist` positions back */
    int      k;                        /* number of codebooks (2..64)          */
    uint8_t  map[256];                 /* context byte value -> codebook       */
    uint8_t  len[CTX_MAX_K][256];      /* code lengths of each codebook        */
    uint64_t bits;                     /* exact payload size in bits           */
} ctx_model;

typedef struct ctx_work ctx_work;     /* reusable scratch memory */

ctx_work *ctx_work_new(size_t max_block);
void      ctx_work_free(ctx_work *w);

/* Find the best context model for a block. level 1 = normal, 2 = max effort.
 * limit_bits = size of the best alternative (classic Huffman or stored).
 * Returns 1 and fills *m on success, 0 if context modelling cannot help. */
int ctx_analyze(ctx_work *w, const uint8_t *data, size_t n, int level, uint64_t limit_bits,
                ctx_model *m);

/* Bits needed for the model header + map + tables (no data). */
uint64_t ctx_header_bits(const ctx_model *m);

/* Order-0 and order-d conditional entropy of a buffer, in bits (for reports). */
double entropy0_bits(const uint8_t *data, size_t n);
double entropy_ctx_bits(const uint8_t *data, size_t n, int dist);

#endif
