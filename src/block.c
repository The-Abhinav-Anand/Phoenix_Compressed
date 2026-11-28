/*
 * block.c - block encoder and decoder.
 *
 * Payload layouts (bit fields are MSB first):
 *   STORED : the n raw bytes
 *   RLE    : 1 byte, repeated n times
 *   HUFF   : code-length table | codes | zero padding | [segment directory]
 *   CTX    : distance d (8 bits) | k-1 (6 bits) | context map (256 x w bits,
 *            w = bits for k-1) | k tables | codes | zero padding | [directory]
 *            byte i is coded with table map[ CTX_AT(x, i, d) ].
 *
 * Segment directory (only when the block has 2+ segments of 16 KB):
 *   for every segment: u32 bit offset of its first code, u32 CRC-32 of its
 *   original bytes; then a u32 CRC-32 of the directory. Normal decoding just
 *   checks it; the repair path uses it to decode the healthy segments of a
 *   damaged block on their own.
 */
#include "block.h"

#include <stdlib.h>
#include <string.h>

#include "bitio.h"
#include "crc32.h"
#include "huffman.h"
#include "util.h"

struct block_enc {
    int       level;
    ctx_work *cw;
    ctx_model model;
    huf_code  codes[CTX_MAX_K];
    uint32_t *seg_bits;     /* bit position where each segment starts */
};

struct block_dec {
    huf_dtable t[CTX_MAX_K];
    uint8_t    map[256];
    size_t     dist;
    int        k;
};

static unsigned width_for(int k)
{
    unsigned b = 0;
    while ((1 << b) < k) b++;
    return b;
}

static size_t seg_count(size_t n)
{
    return (n + SEG_SIZE - 1) >> SEG_LOG2;
}

static size_t dir_bytes(size_t n)
{
    size_t S = seg_count(n);
    return S >= 2 ? 8 * S + 4 : 0;
}

const char *block_type_name(int type)
{
    switch (type) {
    case BT_END: return "end";
    case BT_STORED: return "stored";
    case BT_RLE: return "rle";
    case BT_HUFF: return "huffman";
    case BT_CTX: return "context";
    default: return "?";
    }
}

block_enc *benc_new(size_t max_block, int level)
{
    block_enc *e = (block_enc *)xcalloc(1, sizeof *e);
    e->level = level;
    e->seg_bits = (uint32_t *)xmalloc(sizeof(uint32_t) * (seg_count(max_block) + 1));
    if (level > LEVEL_CLASSIC) e->cw = ctx_work_new(max_block);
    return e;
}

void benc_free(block_enc *e)
{
    if (!e) return;
    ctx_work_free(e->cw);
    free(e->seg_bits);
    free(e);
}

static int all_same(const uint8_t *x, size_t n)
{
    size_t i;
    for (i = 1; i < n; i++)
        if (x[i] != x[0]) return 0;
    return 1;
}

/* Decide the block type. Leaves the order-0 lengths in len0 and, for CTX,
 * the model in e->model. */
static int plan_block(block_enc *e, const uint8_t *in, size_t n, uint8_t len0[256],
                      block_info *info)
{
    uint32_t counts[256];
    uint64_t best, extra = dir_bytes(n);
    size_t i;
    int type = BT_STORED;

    memset(info, 0, sizeof *info);
    if (all_same(in, n)) return info->type = BT_RLE;

    memset(counts, 0, sizeof counts);
    for (i = 0; i < n; i++) counts[in[i]]++;
    huf_build_lengths(counts, len0);
    info->huff_bits = huf_table_bits(len0) + huf_data_bits(counts, len0) + 8 * extra;

    best = n; /* stored size in bytes */
    if ((info->huff_bits + 7) / 8 < best) {
        best = (info->huff_bits + 7) / 8;
        type = BT_HUFF;
    }
    if (e->level > LEVEL_CLASSIC && best > extra &&
        ctx_analyze(e->cw, in, n, e->level, (best - extra) * 8, &e->model)) {
        info->ctx_bits = e->model.bits + 8 * extra;
        info->ctx_dist = e->model.dist;
        info->ctx_k = e->model.k;
        if ((info->ctx_bits + 7) / 8 < best) {
            best = (info->ctx_bits + 7) / 8;
            type = BT_CTX;
        }
    }
    return info->type = type;
}

/* Appends the segment directory after the (byte-aligned) codes. */
static size_t put_directory(const block_enc *e, const uint8_t *in, size_t n, uint8_t *out,
                            size_t pos, size_t cap)
{
    size_t S = seg_count(n), j, db = dir_bytes(n);
    uint8_t *dir = out + pos;
    if (!db) return pos;
    if (pos + db > cap) return cap + 1; /* does not fit: caller falls back */
    for (j = 0; j < S; j++) {
        size_t start = j << SEG_LOG2, len = n - start < SEG_SIZE ? n - start : SEG_SIZE;
        put32(dir + 8 * j, e->seg_bits[j]);
        put32(dir + 8 * j + 4, crc32_update(0, in + start, len));
    }
    put32(dir + 8 * S, crc32_update(0, dir, 8 * S));
    return pos + db;
}

#define BITS_SO_FAR(w) ((uint32_t)((w).pos * 8 + (w).nbits))

size_t benc_encode(block_enc *e, const uint8_t *in, size_t n, uint8_t *out, block_info *info)
{
    uint8_t len0[256];
    bitwriter w;
    size_t i, size;
    int type = plan_block(e, in, n, len0, info);

    if (type == BT_RLE) {
        out[0] = in[0];
        return 1;
    }
    if (type == BT_STORED) {
        memcpy(out, in, n);
        return n;
    }
    bw_init(&w, out, n);
    if (type == BT_HUFF) {
        huf_code *c = &e->codes[0];
        memcpy(c->len, len0, 256);
        huf_assign_codes(c);
        huf_write_table(&w, c->len);
        for (i = 0; i < n; i++) {
            if (!(i & SEG_MASK)) e->seg_bits[i >> SEG_LOG2] = BITS_SO_FAR(w);
            bw_put(&w, c->code[in[i]], c->len[in[i]]);
        }
    } else {
        const ctx_model *m = &e->model;
        unsigned wd = width_for(m->k);
        int k;
        bw_put(&w, (uint32_t)m->dist, 8);
        bw_put(&w, (uint32_t)(m->k - 1), CTX_K_BITS);
        for (k = 0; k < 256; k++) bw_put(&w, m->map[k], wd);
        for (k = 0; k < m->k; k++) {
            memcpy(e->codes[k].len, m->len[k], 256);
            huf_assign_codes(&e->codes[k]);
            huf_write_table(&w, m->len[k]);
        }
        for (i = 0; i < n; i++) {
            const huf_code *c = &e->codes[m->map[CTX_AT(in, i, m->dist)]];
            if (!(i & SEG_MASK)) e->seg_bits[i >> SEG_LOG2] = BITS_SO_FAR(w);
            bw_put(&w, c->code[in[i]], c->len[in[i]]);
        }
    }
    size = bw_finish(&w);
    if (!w.overflow) size = put_directory(e, in, n, out, size, n);
    if (w.overflow || size >= n) { /* safety net - should never trigger */
        info->type = BT_STORED;
        memcpy(out, in, n);
        return n;
    }
    return size;
}

int benc_plan(block_enc *e, const uint8_t *in, size_t n, uint8_t len0[256], ctx_model *model,
              block_info *info)
{
    int type = plan_block(e, in, n, len0, info);
    if (type == BT_CTX && model) *model = e->model;
    return type;
}

int block_costs(block_enc *e, const uint8_t *in, size_t n, uint8_t *costs, block_info *info)
{
    uint8_t len0[256];
    size_t i;
    int type = plan_block(e, in, n, len0, info);
    for (i = 0; i < n; i++) {
        switch (type) {
        case BT_RLE: costs[i] = 0; break;
        case BT_STORED: costs[i] = 8; break;
        case BT_HUFF: costs[i] = len0[in[i]]; break;
        default: {
            const ctx_model *m = &e->model;
            costs[i] = m->len[m->map[CTX_AT(in, i, m->dist)]][in[i]];
        }
        }
    }
    return type;
}

/* =============================== decoder ================================== */

block_dec *bdec_new(void)
{
    return (block_dec *)xcalloc(1, sizeof(block_dec));
}

void bdec_free(block_dec *d)
{
    free(d);
}

/* Reads the model (CTX header + tables, or one table) into d. */
static int read_model(block_dec *d, int type, bitreader *r)
{
    uint8_t len[256];
    int c;
    if (type == BT_HUFF) {
        d->k = 1;
        d->dist = 0;
        memset(d->map, 0, sizeof d->map);
        return (huf_read_table(r, len) || huf_build_dtable(len, &d->t[0])) ? -1 : 0;
    }
    d->dist = br_get(r, 8);
    d->k = (int)br_get(r, CTX_K_BITS) + 1;
    if (d->dist == 0) return -1;
    {
        unsigned wd = width_for(d->k);
        for (c = 0; c < 256; c++) {
            d->map[c] = (uint8_t)br_get(r, wd);
            if (d->map[c] >= d->k) return -1;
        }
    }
    for (c = 0; c < d->k; c++)
        if (huf_read_table(r, len) || huf_build_dtable(len, &d->t[c])) return -1;
    return 0;
}

/* decode one symbol with table t; returns -1 on an invalid code */
#define DECODE_ONE(t, dst)                                   \
    do {                                                     \
        uint32_t e_ = (t)[br_peek(r, HUF_MAXBITS)];          \
        if (!e_) return -1;                                  \
        br_skip(r, e_ >> 8);                                 \
        (dst) = (uint8_t)e_;                                 \
    } while (0)

/* Decodes out[start..end) - one segment - from the reader. */
static int decode_segment(const block_dec *d, bitreader *r, uint8_t *out, size_t start, size_t end)
{
    size_t i = start;
    if (d->dist == 0) { /* classic Huffman: one table */
        const uint16_t *t = d->t[0].e;
        for (; i + 4 <= end; i += 4) { /* one refill gives >= 56 bits = 4+ codes */
            br_refill(r);
            DECODE_ONE(t, out[i]);
            DECODE_ONE(t, out[i + 1]);
            DECODE_ONE(t, out[i + 2]);
            DECODE_ONE(t, out[i + 3]);
        }
        for (; i < end; i++) {
            br_refill(r);
            DECODE_ONE(t, out[i]);
        }
    } else {
        const uint8_t *map = d->map;
        size_t dist = d->dist, lim = start + dist < end ? start + dist : end;
        for (; i < lim; i++) { /* first bytes of a segment: context 0 */
            br_refill(r);
            DECODE_ONE(d->t[map[0]].e, out[i]);
        }
        for (; i + 4 <= end; i += 4) {
            br_refill(r);
            DECODE_ONE(d->t[map[out[i - dist]]].e, out[i]);
            DECODE_ONE(d->t[map[out[i + 1 - dist]]].e, out[i + 1]);
            DECODE_ONE(d->t[map[out[i + 2 - dist]]].e, out[i + 2]);
            DECODE_ONE(d->t[map[out[i + 3 - dist]]].e, out[i + 3]);
        }
        for (; i < end; i++) {
            br_refill(r);
            DECODE_ONE(d->t[map[out[i - dist]]].e, out[i]);
        }
    }
    return 0;
}

int bdec_decode(block_dec *d, int type, const uint8_t *pl, size_t plen, uint8_t *out, size_t n)
{
    bitreader rd, *r = &rd;
    size_t S, db, code_len, j;
    const uint8_t *dir;

    if (n == 0) return -1;
    switch (type) {
    case BT_STORED:
        if (plen != n) return -1;
        memcpy(out, pl, n);
        return 0;
    case BT_RLE:
        if (plen != 1) return -1;
        memset(out, pl[0], n);
        return 0;
    case BT_HUFF:
    case BT_CTX:
        break;
    default:
        return -1;
    }
    S = seg_count(n);
    db = dir_bytes(n);
    if (plen <= db) return -1;
    code_len = plen - db;
    dir = pl + code_len;
    if (db && get32(dir + 8 * S) != crc32_update(0, dir, 8 * S)) return -1;
    br_init(r, pl, code_len);
    if (read_model(d, type, r)) return -1;
    for (j = 0; j < S; j++) {
        size_t start = j << SEG_LOG2, end = n - start < SEG_SIZE ? n : start + SEG_SIZE;
        if (db && br_consumed(r) != get32(dir + 8 * j)) return -1;
        if (decode_segment(d, r, out, start, end)) return -1;
    }
    return (!br_overrun(r) && (br_consumed(r) + 7) / 8 == code_len) ? 0 : -1;
}

int bdec_salvage(block_dec *d, int type, const uint8_t *pl, size_t plen, uint8_t *out, size_t n,
                 uint8_t *seg_ok)
{
    bitreader rd;
    size_t S = seg_count(n), db = dir_bytes(n), code_len, j;
    const uint8_t *dir;
    int good = 0;

    if ((type != BT_HUFF && type != BT_CTX) || S < 2 || plen <= db) return -1;
    code_len = plen - db;
    dir = pl + code_len;
    if (get32(dir + 8 * S) != crc32_update(0, dir, 8 * S)) return -1;
    br_init(&rd, pl, code_len);
    if (read_model(d, type, &rd)) return -1;
    for (j = 0; j < S; j++) {
        size_t start = j << SEG_LOG2, end = n - start < SEG_SIZE ? n : start + SEG_SIZE;
        uint64_t off = get32(dir + 8 * j);
        int ok = 0;
        if (off < (uint64_t)code_len * 8) {
            br_init(&rd, pl + off / 8, code_len - (size_t)(off / 8));
            br_refill(&rd);
            br_skip(&rd, (unsigned)(off % 8));
            ok = !decode_segment(d, &rd, out, start, end) &&
                 crc32_update(0, out + start, end - start) == get32(dir + 8 * j + 4);
        }
        if (!ok) memset(out + start, 0, end - start);
        seg_ok[j] = (uint8_t)ok;
        good += ok;
    }
    return good;
}
