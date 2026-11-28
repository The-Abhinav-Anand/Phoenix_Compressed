/*
 * unit.c - unit tests for the Phoenix modules.  Build: make test
 * Each check prints nothing on success; failures print file:line and the
 * program exits non-zero at the end.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/bitio.h"
#include "../src/block.h"
#include "../src/context.h"
#include "../src/crc32.h"
#include "../src/heal.h"
#include "../src/huffman.h"
#include "../src/util.h"

static int failures = 0, checks = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        checks++;                                                                \
        if (!(cond)) {                                                           \
            failures++;                                                          \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
        }                                                                        \
    } while (0)

static uint64_t rng = 12345;
static uint32_t rnd(uint32_t n) { return (uint32_t)(phx_rand(&rng) % n); }

/* --------------------------------------------------------------- CRC ---- */
static void test_crc(void)
{
    uint8_t buf[5000];
    int t;
    CHECK(crc32_update(0, "123456789", 9) == 0xCBF43926u);
    CHECK(crc32_update(crc32_update(0, "1234", 4), "56789", 5) == 0xCBF43926u);
    for (t = 0; t < 200; t++) {
        size_t n = 1 + rnd(sizeof buf), i;
        uint32_t crc;
        int64_t bit, found;
        for (i = 0; i < n; i++) buf[i] = (uint8_t)rnd(256);
        crc = crc32_update(0, buf, n);
        CHECK(crc32_locate_bit(buf, n, crc) == CRC_LOCATE_CLEAN);
        bit = (int64_t)rnd((uint32_t)(n * 8));
        buf[bit >> 3] ^= (uint8_t)(1u << (bit & 7));
        found = crc32_locate_bit(buf, n, crc);
        CHECK(found == bit);
        buf[bit >> 3] ^= (uint8_t)(1u << (bit & 7));
        CHECK(crc32_locate_bit(buf, n, crc ^ (1u << rnd(32))) == CRC_LOCATE_IN_CRC);
        /* two flipped bits must NOT be "located" as one */
        buf[0] ^= 1;
        buf[n - 1] ^= 0x80;
        if (n > 1) CHECK(crc32_locate_bit(buf, n, crc) == CRC_LOCATE_NOT_FOUND);
    }
}

/* ------------------------------------------------------------ bit I/O ---- */
static void test_bitio(void)
{
    uint8_t buf[4096];
    uint32_t vals[1000], lens[1000];
    bitwriter w;
    bitreader r;
    int i;
    bw_init(&w, buf, sizeof buf);
    for (i = 0; i < 1000; i++) {
        lens[i] = 1 + rnd(24);
        vals[i] = (uint32_t)(phx_rand(&rng) & ((1u << lens[i]) - 1));
        if (i % 7 == 0) bw_put_gamma(&w, vals[i] | 1u);
        else bw_put(&w, vals[i], lens[i]);
    }
    bw_finish(&w);
    CHECK(!w.overflow);
    br_init(&r, buf, w.pos);
    for (i = 0; i < 1000; i++) {
        if (i % 7 == 0) CHECK(br_get_gamma(&r, 31) == (vals[i] | 1u));
        else CHECK(br_get(&r, lens[i]) == vals[i]);
    }
    CHECK(!br_overrun(&r));
}

/* ---------------------------------------------------- textbook Huffman ---- */
/* Exam questions from the DSA papers: codes and totals must match the notes. */
static void exam_case(const uint64_t *w, int n, const char **expect, uint64_t total_bits)
{
    huf_tree t;
    int depth[64], i;
    uint64_t total = 0;
    huf_tree_build(w, n, &t);
    huf_tree_depths(&t, depth);
    for (i = 0; i < n; i++) {
        /* walk from root to leaf i, building the code */
        char code[64];
        int node = t.root, len = 0;
        while (node >= t.n) {
            /* find which child leads to leaf i */
            int l = t.left[node], found = 0, stack[64], sp = 0;
            stack[sp++] = l;
            while (sp) {
                int x = stack[--sp];
                if (x == i) { found = 1; break; }
                if (x >= t.n) { stack[sp++] = t.left[x]; stack[sp++] = t.right[x]; }
            }
            code[len++] = found ? '0' : '1';
            node = found ? l : t.right[node];
        }
        code[len] = 0;
        CHECK(strcmp(code, expect[i]) == 0);
        total += w[i] * (uint64_t)depth[i];
    }
    CHECK(total == total_bits);
    huf_tree_free(&t);
}

static void test_tree(void)
{
    /* A11 B12 C13 D14 E24 -> C=00 D=01 A=100 B=101 E=11, 171 bits */
    uint64_t w1[] = { 11, 12, 13, 14, 24 };
    const char *c1[] = { "100", "101", "00", "01", "11" };
    /* a30 b25 c20 d10 e15 -> c=00 b=01 d=100 e=101 a=11, 225 bits */
    uint64_t w2[] = { 30, 25, 20, 10, 15 };
    const char *c2[] = { "11", "01", "00", "100", "101" };
    /* P30 Q3 R6 S12 T34 U7 -> T=0 P=11 S=100 U=1010 Q=10110 R=10111, 203 bits */
    uint64_t w3[] = { 30, 3, 6, 12, 34, 7 };
    const char *c3[] = { "11", "10110", "10111", "100", "0", "1010" };
    exam_case(w1, 5, c1, 171);
    exam_case(w2, 5, c2, 225);
    exam_case(w3, 6, c3, 203);
}

static int kraft_ok(const uint8_t *len)
{
    uint32_t k = 0;
    int s, used = 0;
    for (s = 0; s < 256; s++)
        if (len[s]) { k += 1u << (HUF_MAXBITS - len[s]); used++; }
    return used == 1 ? k == HUF_TSIZE / 2 : k == HUF_TSIZE;
}

static void test_lengths(void)
{
    uint32_t counts[256];
    uint8_t len[256], len2[256];
    huf_dtable dt;
    int s, t;
    /* Fibonacci weights force a very deep tree -> length limiting kicks in */
    memset(counts, 0, sizeof counts);
    counts[0] = 1;
    counts[1] = 1;
    for (s = 2; s < 40; s++) counts[s] = counts[s - 1] + counts[s - 2];
    huf_build_lengths(counts, len);
    for (s = 0; s < 256; s++) CHECK(len[s] <= HUF_MAXBITS);
    CHECK(kraft_ok(len));
    CHECK(huf_build_dtable(len, &dt) == 0);
    /* random distributions: table round trip + validity */
    for (t = 0; t < 300; t++) {
        uint8_t buf[1024];
        bitwriter w;
        bitreader r;
        int used = 1 + (int)rnd(256);
        memset(counts, 0, sizeof counts);
        for (s = 0; s < used; s++) counts[rnd(256)] += 1 + (t % 3 ? rnd(1000) : rnd(1u << rnd(20)));
        huf_build_lengths(counts, len);
        CHECK(kraft_ok(len));
        for (s = 0; s < 256; s++) CHECK((counts[s] != 0) == (len[s] != 0));
        bw_init(&w, buf, sizeof buf);
        huf_write_table(&w, len);
        bw_finish(&w);
        CHECK(w.pos * 8 >= huf_table_bits(len) && w.pos * 8 < huf_table_bits(len) + 8);
        br_init(&r, buf, w.pos);
        CHECK(huf_read_table(&r, len2) == 0);
        CHECK(memcmp(len, len2, 256) == 0);
        CHECK(huf_build_dtable(len, &dt) == 0);
    }
    /* invalid tables are rejected */
    memset(len, 0, 256);
    len[1] = 1; len[2] = 1; len[3] = 1; /* Kraft sum > 1 */
    CHECK(huf_build_dtable(len, &dt) != 0);
    memset(len, 0, 256);
    len[1] = 2; len[2] = 2; len[3] = 2; /* incomplete code */
    CHECK(huf_build_dtable(len, &dt) != 0);
}

/* -------------------------------------------------------- block codec ---- */
static void make_data(uint8_t *x, size_t n, int kind)
{
    size_t i;
    static const char *words[] = { "the ", "quick ", "brown ", "fox ", "jumps ", "over ",
                                   "lazy ", "dog ", "and ", "Huffman ", "codes\n", "a " };
    switch (kind) {
    case 0: for (i = 0; i < n; i++) x[i] = (uint8_t)rnd(256); break;           /* random   */
    case 1: for (i = 0; i < n; i++) x[i] = (uint8_t)(rnd(4) == 0 ? 'b' : 'a'); break;
    case 2: { /* text-like */
        size_t p = 0;
        while (p < n) {
            const char *wd = words[rnd(12)];
            while (*wd && p < n) x[p++] = (uint8_t)*wd++;
        }
        break;
    }
    case 3: { /* RGB-like: each channel drifts slowly, so byte i ~ byte i-3 */
        int v[3] = { 30, 120, 200 };
        for (i = 0; i < n; i++) {
            int c = (int)(i % 3);
            v[c] = (v[c] + (int)rnd(5) - 2) & 255;
            x[i] = (uint8_t)v[c];
        }
        break;
    }
    case 4: for (i = 0; i < n; i++) x[i] = (uint8_t)((i * 7) ^ (i >> 5)); break;
    case 5: for (i = 0; i < n; i++) x[i] = 42; break;                                /* RLE */
    default: for (i = 0; i < n; i++) x[i] = (uint8_t)(rnd(100) < 97 ? 0 : rnd(256)); break; /* skewed */
    }
}

static void test_blocks(void)
{
    size_t sizes[] = { 1, 2, 3, 7, 100, 255, 256, 257, 1000, 4096, 65536, 262144 };
    int levels[] = { LEVEL_CLASSIC, LEVEL_SMART, LEVEL_MAX };
    int li, kind, si;
    uint8_t *in = (uint8_t *)xmalloc(262144), *pl = (uint8_t *)xmalloc(262144),
            *out = (uint8_t *)xmalloc(262144);
    block_dec *dec = bdec_new();
    for (li = 0; li < 3; li++) {
        block_enc *enc = benc_new(262144, levels[li]);
        for (kind = 0; kind < 7; kind++)
            for (si = 0; si < (int)(sizeof sizes / sizeof sizes[0]); si++) {
                size_t n = sizes[si], plen;
                block_info info;
                if (li == 2 && n > 65536) continue; /* keep the test quick */
                make_data(in, n, kind);
                plen = benc_encode(enc, in, n, pl, &info);
                CHECK(plen <= n);
                memset(out, 0xAA, n);
                CHECK(bdec_decode(dec, info.type, pl, plen, out, n) == 0);
                CHECK(memcmp(in, out, n) == 0);
                if (kind == 0 && n >= 4096) CHECK(info.type == BT_STORED);
                if (kind == 5) CHECK(info.type == BT_RLE);
                if (kind == 2 && n >= 65536 && li > 0) CHECK(info.type == BT_CTX);
                if (kind == 3 && n >= 65536 && li > 0) CHECK(info.type == BT_CTX && info.ctx_dist == 3);
                /* every corruption of a payload must be rejected or decode
                   safely (no crash); we only check it does not crash here */
                if (plen > 2 && n <= 4096) {
                    int t;
                    for (t = 0; t < 20; t++) {
                        size_t pos = rnd((uint32_t)plen);
                        pl[pos] ^= (uint8_t)(1 + rnd(255));
                        (void)bdec_decode(dec, info.type, pl, plen, out, n);
                        (void)bdec_decode(dec, BT_CTX, pl, plen, out, n);
                        (void)bdec_decode(dec, BT_HUFF, pl, plen, out, n);
                    }
                }
            }
        benc_free(enc);
    }
    bdec_free(dec);
    free(in);
    free(pl);
    free(out);
}

/* ---------------------------------------- segment salvage (16 KB parts) ---- */
static void test_salvage(void)
{
    size_t n = 200000, plen, i;
    uint8_t *in = (uint8_t *)xmalloc(n), *pl = (uint8_t *)xmalloc(n), *out = (uint8_t *)xmalloc(n);
    uint8_t ok[16];
    block_enc *enc = benc_new(262144, LEVEL_SMART);
    block_dec *dec = bdec_new();
    block_info info;
    int kind, t;
    for (kind = 2; kind <= 3; kind++) {
        make_data(in, n, kind);
        plen = benc_encode(enc, in, n, pl, &info);
        CHECK(info.type == BT_CTX);
        /* undamaged: every segment is good */
        CHECK(bdec_salvage(dec, info.type, pl, plen, out, n, ok) == 13);
        CHECK(memcmp(in, out, n) == 0);
        for (t = 0; t < 30; t++) {
            /* damage a few bytes in the middle of the code area */
            size_t pos = 3000 + rnd((uint32_t)(plen - 6000)), good = 0;
            int got;
            uint8_t save = pl[pos];
            pl[pos] ^= (uint8_t)(1 + rnd(255));
            /* (the block decoder alone may accept some damage; the CRCs in the
               container catch it - here we only check it does not crash) */
            (void)bdec_decode(dec, info.type, pl, plen, out, n);
            got = bdec_salvage(dec, info.type, pl, plen, out, n, ok);
            CHECK(got >= 11); /* one byte hits at most 2 segments */
            for (i = 0; i < 13; i++) {
                size_t start = i * 16384, len = n - start < 16384 ? n - start : 16384;
                if (ok[i]) { CHECK(memcmp(in + start, out + start, len) == 0); good++; }
            }
            CHECK((int)good == got);
            pl[pos] = save;
        }
    }
    bdec_free(dec);
    benc_free(enc);
    free(in);
    free(pl);
    free(out);
}

/* ----------------------------------------------------- Reed-Solomon ---- */
static void test_rs(void)
{
    int t;
    gf_init();
    {
        int a;
        for (a = 1; a < 256; a++) CHECK(gf_mul((uint8_t)a, gf_inv((uint8_t)a)) == 1);
    }
    for (t = 0; t < 300; t++) {
        uint32_t k = 1 + rnd(128), m = 1 + rnd(8), s = 1 + rnd(300), i, j;
        uint64_t L = (uint64_t)k * s - rnd(s); /* last stripe may be short */
        uint8_t *data, *orig, *par;
        int bad[128], nbad = 0, ok;
        if (L == 0) L = 1;
        if ((L + s - 1) / s != k) continue;
        data = (uint8_t *)xmalloc((size_t)(k * s));
        orig = (uint8_t *)xmalloc((size_t)(k * s));
        par = (uint8_t *)xcalloc(m, s);
        for (i = 0; i < L; i++) data[i] = (uint8_t)rnd(256);
        memset(data + L, 0, (size_t)(k * s - L));
        memcpy(orig, data, (size_t)(k * s));
        for (i = 0; i < k; i++)
            for (j = 0; j < m; j++) rs_accumulate(par + (size_t)j * s, data + (size_t)i * s, s, j, i);
        /* erase up to m random stripes and rebuild them */
        for (i = 0; i < k; i++) bad[i] = 0;
        for (j = 0; j < m && j < k; j++) {
            uint32_t z = rnd(k);
            if (!bad[z]) { bad[z] = 1; nbad++; memset(data + (size_t)z * s, (int)rnd(256), s); }
        }
        {
            const uint8_t *prow[8];
            int pok[8];
            for (j = 0; j < m; j++) { prow[j] = par + (size_t)j * s; pok[j] = 1; }
            ok = rs_rebuild(data, k, s, bad, prow, pok, m);
        }
        CHECK(ok == 0);
        CHECK(memcmp(data, orig, (size_t)(k * s)) == 0);
        free(data);
        free(orig);
        free(par);
        (void)nbad;
    }
}

int main(void)
{
    test_crc();
    test_bitio();
    test_tree();
    test_lengths();
    test_blocks();
    test_salvage();
    test_rs();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
