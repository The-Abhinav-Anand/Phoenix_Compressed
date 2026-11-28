/*
 * block.h - compressing / decompressing one block (default 256 KB).
 *
 * Every block picks the cheapest of four encodings:
 *   STORED  raw bytes (so incompressible data never grows)
 *   RLE     the whole block is one repeated byte
 *   HUFF    classic Huffman: one canonical code table
 *   CTX     context-aware Huffman: up to 64 tables chosen by an earlier byte
 */
#ifndef PHX_BLOCK_H
#define PHX_BLOCK_H

#include <stddef.h>
#include <stdint.h>

#include "context.h"

enum { BT_END = 0, BT_STORED = 1, BT_RLE = 2, BT_HUFF = 3, BT_CTX = 4 };

/* Compression levels */
enum { LEVEL_CLASSIC = 0, LEVEL_SMART = 1, LEVEL_MAX = 2 };

typedef struct {
    int      type;
    uint64_t huff_bits;   /* size classic Huffman would need (bits)      */
    uint64_t ctx_bits;    /* size of the context model (0 if not tried)  */
    int      ctx_dist;    /* chosen context distance (CTX blocks)        */
    int      ctx_k;       /* number of codebooks (CTX blocks)            */
} block_info;

typedef struct block_enc block_enc;
typedef struct block_dec block_dec;

block_enc *benc_new(size_t max_block, int level);
void       benc_free(block_enc *e);

/* Encodes n >= 1 bytes. `out` must have room for n bytes (payloads are never
 * larger than the input). Returns the payload length and fills *info. */
size_t benc_encode(block_enc *e, const uint8_t *in, size_t n, uint8_t *out, block_info *info);

block_dec *bdec_new(void);
void       bdec_free(block_dec *d);

/* Returns 0 on success, -1 if the payload is invalid. Never reads or writes
 * outside the given buffers, whatever the payload contains. */
int bdec_decode(block_dec *d, int type, const uint8_t *payload, size_t plen, uint8_t *out,
                size_t n);

/* Repair path for a damaged HUFF/CTX payload with 2+ segments: decodes every
 * 16 KB segment on its own and checks it against the segment directory.
 * Good segments are written to out, bad ones are zero-filled; seg_ok[j]
 * tells which. Returns the number of good segments, or -1 if the tables or
 * the directory themselves are unreadable. */
int bdec_salvage(block_dec *d, int type, const uint8_t *payload, size_t plen, uint8_t *out,
                 size_t n, uint8_t *seg_ok);

/* Per-byte cost in bits under the model the encoder would choose
 * (used by the heatmap). costs[i] = bits spent on byte i. */
int block_costs(block_enc *e, const uint8_t *in, size_t n, uint8_t *costs, block_info *info);

/* The decision the encoder would make, without writing anything: returns the
 * block type, fills len0 (classic code lengths) and, for BT_CTX, *model. */
int benc_plan(block_enc *e, const uint8_t *in, size_t n, uint8_t len0[256], ctx_model *model,
              block_info *info);

const char *block_type_name(int type);

#endif
