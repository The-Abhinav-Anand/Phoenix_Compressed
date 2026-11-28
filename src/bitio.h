/*
 * bitio.h - reading and writing individual bits, most significant bit first.
 *
 * "MSB first" means the code 101 is stored exactly as you would write it on
 * paper: first the 1, then the 0, then the 1. This matches the textbook
 * Huffman tree (left = 0, right = 1) and makes hex dumps easy to read.
 */
#ifndef PHX_BITIO_H
#define PHX_BITIO_H

#include <stddef.h>
#include <stdint.h>

/* ------------------------------ writer --------------------------------- */

typedef struct {
    uint8_t *buf;
    size_t   cap, pos;   /* capacity and bytes written                    */
    uint64_t acc;        /* pending bits live in the low `nbits` bits     */
    unsigned nbits;
    int      overflow;   /* set if more bytes were needed than `cap`      */
} bitwriter;

static inline void bw_init(bitwriter *w, uint8_t *buf, size_t cap)
{
    w->buf = buf;
    w->cap = cap;
    w->pos = 0;
    w->acc = 0;
    w->nbits = 0;
    w->overflow = 0;
}

/* Append the lowest `n` bits of `value` (n <= 32). Bits are collected in a
 * 64-bit accumulator and written four bytes at a time. */
static inline void bw_put(bitwriter *w, uint32_t value, unsigned n)
{
    if (n == 0) return;
    w->acc = (w->acc << n) | (value & (uint32_t)((n == 32) ? 0xFFFFFFFFu : ((1u << n) - 1)));
    w->nbits += n;
    if (w->nbits >= 32) {
        uint32_t v;
        w->nbits -= 32;
        v = (uint32_t)(w->acc >> w->nbits);
        if (w->pos + 4 <= w->cap) {
            w->buf[w->pos] = (uint8_t)(v >> 24);
            w->buf[w->pos + 1] = (uint8_t)(v >> 16);
            w->buf[w->pos + 2] = (uint8_t)(v >> 8);
            w->buf[w->pos + 3] = (uint8_t)v;
        } else {
            w->overflow = 1;
        }
        w->pos += 4;
    }
}

/* Elias-gamma code for v >= 1: (bits-1) zeros, then v in binary. */
static inline void bw_put_gamma(bitwriter *w, uint32_t v)
{
    unsigned nb = 0;
    while ((v >> nb) > 1) nb++;
    bw_put(w, 0, nb);
    bw_put(w, v, nb + 1);
}

static inline unsigned gamma_bits(uint32_t v)
{
    /* 2*floor(log2 v) + 1, by table for the common small values */
    static const uint8_t t[17] = { 0, 1, 3, 3, 5, 5, 5, 5, 7, 7, 7, 7, 7, 7, 7, 7, 9 };
    unsigned nb = 4;
    if (v <= 16) return t[v];
    while ((v >> nb) > 1) nb++;
    return 2 * nb + 1;
}

/* Pad with zero bits to a whole byte; returns the number of bytes used. */
static inline size_t bw_finish(bitwriter *w)
{
    if (w->nbits & 7) {
        unsigned pad = 8 - (w->nbits & 7);
        w->acc <<= pad;
        w->nbits += pad;
    }
    while (w->nbits >= 8) {
        w->nbits -= 8;
        if (w->pos < w->cap) w->buf[w->pos] = (uint8_t)(w->acc >> w->nbits);
        else w->overflow = 1;
        w->pos++;
    }
    return w->pos;
}

/* ------------------------------ reader --------------------------------- */

typedef struct {
    const uint8_t *start, *p, *end;
    uint64_t acc;        /* next bit is the most significant bit of acc */
    int      nbits;      /* valid bits in acc                           */
    uint64_t zeros;      /* zero bytes fed in after the end of input    */
} bitreader;

static inline void br_init(bitreader *r, const uint8_t *buf, size_t len)
{
    r->start = r->p = buf;
    r->end = buf + len;
    r->acc = 0;
    r->nbits = 0;
    r->zeros = 0;
}

/* Top up the accumulator to at least 56 bits. Fast path: load 8 bytes at
 * once (bits beyond the counted ones are correct future bits, so OR-ing
 * them again later is harmless). Near the end we go byte by byte and feed
 * zeros past the end (counted), so we never read outside the buffer. */
static inline void br_refill(bitreader *r)
{
    if (r->nbits > 56) return;
    if (r->end - r->p >= 8) {
        const uint8_t *q = r->p;
        uint64_t v = ((uint64_t)q[0] << 56) | ((uint64_t)q[1] << 48) | ((uint64_t)q[2] << 40) |
                     ((uint64_t)q[3] << 32) | ((uint64_t)q[4] << 24) | ((uint64_t)q[5] << 16) |
                     ((uint64_t)q[6] << 8) | (uint64_t)q[7];
        r->acc |= v >> r->nbits;
        r->p += (63 - r->nbits) >> 3;
        r->nbits |= 56;
        return;
    }
    while (r->nbits <= 56) {
        uint64_t byte;
        if (r->p < r->end) byte = *r->p++;
        else { byte = 0; r->zeros++; }
        r->acc |= byte << (56 - r->nbits);
        r->nbits += 8;
    }
}

/* Look at the next n bits (1..32) without consuming them. Call br_refill first
 * (it guarantees >= 56 bits, enough for 5 codes of 11 bits). */
static inline uint32_t br_peek(const bitreader *r, unsigned n)
{
    return (uint32_t)(r->acc >> (64 - n));
}

static inline void br_skip(bitreader *r, unsigned n)
{
    r->acc <<= n;
    r->nbits -= (int)n;
}

static inline uint32_t br_get(bitreader *r, unsigned n)
{
    uint32_t v;
    if (n == 0) return 0;
    br_refill(r);
    v = br_peek(r, n);
    br_skip(r, n);
    return v;
}

/* Reads an Elias-gamma number; returns 0 (invalid) if it has more than
 * `max_zeros` leading zeros, which protects against garbage input. */
static inline uint32_t br_get_gamma(bitreader *r, unsigned max_zeros)
{
    unsigned nb = 0;
    while (br_get(r, 1) == 0) {
        if (++nb > max_zeros) return 0;
    }
    return (nb == 0) ? 1 : ((1u << nb) | br_get(r, nb));
}

/* Total bits consumed so far. */
static inline uint64_t br_consumed(const bitreader *r)
{
    return ((uint64_t)(r->p - r->start) + r->zeros) * 8 - (uint64_t)r->nbits;
}

/* True if the decoder used bits beyond the end of the input. */
static inline int br_overrun(const bitreader *r)
{
    return br_consumed(r) > (uint64_t)(r->end - r->start) * 8;
}

#endif
