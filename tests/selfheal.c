/*
 * selfheal.c - torture tests for the self-healing code.
 *
 *  1. every single bit of a compressed file is flipped, one at a time:
 *     the original must come back exactly every time;
 *  2. random bursts / scattered byte errors within the recovery budget
 *     must be repaired exactly;
 *  3. heavy damage, truncation and pure garbage must never crash and must
 *     keep the undamaged blocks.
 * Run from the repository root: tests/selfheal  (make test does this)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/block.h"
#include "../src/container.h"
#include "../src/util.h"

#define TMP_IN   "tests/tmp/sh_in.bin"
#define TMP_PHX  "tests/tmp/sh.phx"
#define TMP_BAD  "tests/tmp/sh_bad.phx"
#define TMP_OUT  "tests/tmp/sh_out.bin"

static int failures = 0;
static uint64_t rng = 2024;

static void write_file(const char *path, const uint8_t *p, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(p, 1, n, f) != n || fclose(f)) {
        fprintf(stderr, "cannot write %s - run from the repository root with 'make test'\n", path);
        exit(1);
    }
}

static uint8_t *read_file(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    uint8_t *p;
    long sz;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    p = (uint8_t *)xmalloc((size_t)sz + 1);
    *n = fread(p, 1, (size_t)sz, f);
    fclose(f);
    return p;
}

static void make_input(uint8_t *x, size_t n, int kind)
{
    static const char *w[] = { "self ", "healing ", "huffman ", "phoenix ", "tree ", "bits ",
                               "context ", "the ", "of ", "and\n" };
    size_t i = 0;
    if (kind == 0) {
        while (i < n) {
            const char *s = w[phx_rand(&rng) % 10];
            while (*s && i < n) x[i++] = (uint8_t)*s++;
        }
    } else if (kind == 1) {
        for (; i < n; i++) x[i] = (uint8_t)(phx_rand(&rng) % 256);
    } else {
        for (; i < n; i++) x[i] = (uint8_t)((i % 3 == 0) ? i / 7 : (phx_rand(&rng) % 4 ? 7 : phx_rand(&rng)));
    }
}

/* decompress TMP_BAD, compare with the input; returns rc and sets *exact */
static int try_restore(const uint8_t *orig, size_t n, int *exact, phx_report *r)
{
    phx_opts o;
    size_t m = 0;
    uint8_t *got;
    int rc;
    memset(&o, 0, sizeof o);
    remove(TMP_OUT);
    rc = phx_decompress(TMP_BAD, TMP_OUT, &o, r);
    got = read_file(TMP_OUT, &m);
    *exact = got && m == n && !memcmp(got, orig, n);
    free(got);
    return rc;
}

static size_t compress_to(const uint8_t *x, size_t n, int recovery, int block_log2, int level)
{
    phx_opts o;
    phx_report r;
    size_t m = 0;
    uint8_t *p;
    write_file(TMP_IN, x, n);
    memset(&o, 0, sizeof o);
    o.level = level;
    o.block_log2 = block_log2;
    o.recovery = recovery;
    o.progress = 0;
    if (phx_compress(TMP_IN, TMP_PHX, &o, &r) != PHX_OK) {
        fprintf(stderr, "compress failed\n");
        exit(1);
    }
    p = read_file(TMP_PHX, &m);
    free(p);
    return m;
}

static void every_bit(const uint8_t *x, size_t n, int recovery, int block_log2, const char *label)
{
    size_t m, bit, ok = 0, total;
    uint8_t *phx;
    phx_report r;
    compress_to(x, n, recovery, block_log2, LEVEL_SMART);
    phx = read_file(TMP_PHX, &m);
    total = m * 8;
    for (bit = 0; bit < total; bit++) {
        int exact, rc;
        phx[bit >> 3] ^= (uint8_t)(1u << (bit & 7));
        write_file(TMP_BAD, phx, m);
        rc = try_restore(x, n, &exact, &r);
        phx[bit >> 3] ^= (uint8_t)(1u << (bit & 7));
        if (exact && rc == PHX_OK) ok++;
        else if (failures < 20) {
            fprintf(stderr, "  %s: bit %lu (byte %lu of %lu) not repaired, rc=%d\n", label,
                    (unsigned long)bit, (unsigned long)(bit >> 3), (unsigned long)m, rc);
            failures++;
        }
    }
    printf("  %-34s %6lu / %6lu single-bit flips repaired\n", label, (unsigned long)ok,
           (unsigned long)total);
    if (ok != total) failures++;
    free(phx);
}

static void random_damage(const uint8_t *x, size_t n, const char *label)
{
    size_t m, t, ok_burst = 0, ok_scatter = 0, ok_flips = 0, runs = 150;
    uint8_t *phx, *bad;
    phx_report r;
    int exact;
    /* 5% recovery, 4 KB blocks */
    compress_to(x, n, 5, 12, LEVEL_SMART);
    phx = read_file(TMP_PHX, &m);
    bad = (uint8_t *)xmalloc(m);
    for (t = 0; t < runs; t++) {
        /* (a) one burst covering at most m-1 stripes worth of bytes */
        size_t len, pos, j;
        heal_info hi;
        FILE *f = fopen(TMP_PHX, "rb");
        heal_locate(f, (int64_t)m, &hi);
        fclose(f);
        len = 1 + phx_rand(&rng) % ((size_t)(hi.m - 1) * hi.s + 1);
        heal_info_free(&hi);
        pos = phx_rand(&rng) % (m - len);
        memcpy(bad, phx, m);
        for (j = 0; j < len; j++) bad[pos + j] = (uint8_t)phx_rand(&rng);
        write_file(TMP_BAD, bad, m);
        if (try_restore(x, n, &exact, &r) == PHX_OK && exact) ok_burst++;

        /* (b) 1-8 scattered random bytes anywhere */
        memcpy(bad, phx, m);
        for (j = 0; j < 1 + phx_rand(&rng) % 8; j++) bad[phx_rand(&rng) % m] ^= (uint8_t)(1 + phx_rand(&rng) % 255);
        write_file(TMP_BAD, bad, m);
        if (try_restore(x, n, &exact, &r) == PHX_OK && exact) ok_scatter++;

        /* (c) 1-30 flipped bits anywhere */
        memcpy(bad, phx, m);
        for (j = 0; j < 1 + phx_rand(&rng) % 30; j++) {
            size_t b = phx_rand(&rng) % (m * 8);
            bad[b >> 3] ^= (uint8_t)(1u << (b & 7));
        }
        write_file(TMP_BAD, bad, m);
        if (try_restore(x, n, &exact, &r) == PHX_OK && exact) ok_flips++;
    }
    printf("  %-34s bursts %lu/%lu, scattered bytes %lu/%lu, bit flips %lu/%lu\n", label,
           (unsigned long)ok_burst, (unsigned long)runs, (unsigned long)ok_scatter,
           (unsigned long)runs, (unsigned long)ok_flips, (unsigned long)runs);
    if (ok_burst != runs) failures++;
    if (ok_scatter < runs * 95 / 100) failures++;
    if (ok_flips < runs * 95 / 100) failures++;
    free(phx);
    free(bad);
}

/* heavy damage without recovery data: never crash, keep the good blocks */
static void heavy_damage(const uint8_t *x, size_t n, int block_log2, size_t max_burst,
                         const char *label, int garbage)
{
    size_t m, t, kept_total = 0, runs = 200;
    uint8_t *phx, *bad;
    phx_report r;
    int exact, crashes = 0;
    compress_to(x, n, 0, block_log2, LEVEL_SMART);
    phx = read_file(TMP_PHX, &m);
    bad = (uint8_t *)xmalloc(m);
    for (t = 0; t < runs; t++) {
        size_t cap = max_burst < m / 3 ? max_burst : m / 3;
        size_t len = 1 + phx_rand(&rng) % cap, pos = phx_rand(&rng) % (m - len), j, got = 0, same = 0;
        uint8_t *out;
        int rc;
        memcpy(bad, phx, m);
        for (j = 0; j < len; j++) bad[pos + j] = (uint8_t)phx_rand(&rng);
        write_file(TMP_BAD, bad, m);
        rc = try_restore(x, n, &exact, &r);
        if (rc != PHX_OK && rc != PHX_EDAMAGED && rc != PHX_EFORMAT) crashes++;
        out = read_file(TMP_OUT, &got);
        if (out) {
            for (j = 0; j < got && j < n; j++) same += out[j] == x[j];
            kept_total += same;
            free(out);
        }
        if (rc == PHX_OK && !exact) crashes++; /* "OK" must always mean exact */
    }
    printf("  %-34s %lu runs, %.1f%% of bytes still recovered on average\n", label,
           (unsigned long)runs, 100.0 * (double)kept_total / ((double)runs * (double)n));
    if (crashes) {
        printf("  !! %d runs returned a wrong 'OK' or an unexpected code\n", crashes);
        failures++;
    }
    if (!garbage) {
        free(phx);
        free(bad);
        return;
    }
    /* truncations and garbage */
    for (t = 1; t < m; t += 1 + m / 97) {
        write_file(TMP_BAD, phx, t);
        try_restore(x, n, &exact, &r);
    }
    for (t = 0; t < 200; t++) {
        size_t len = 1 + phx_rand(&rng) % 5000, j;
        for (j = 0; j < len && j < m; j++) bad[j] = (uint8_t)phx_rand(&rng);
        if (t % 2) memcpy(bad, phx, len < 64 ? len : 64); /* valid header, garbage after */
        write_file(TMP_BAD, bad, len < m ? len : m);
        try_restore(x, n, &exact, &r);
    }
    printf("  %-34s no crashes\n", "truncated files and garbage");
    free(phx);
    free(bad);
}

int main(void)
{
    uint8_t *x = (uint8_t *)xmalloc(1 << 20);
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("Self-healing torture test\n");
    make_input(x, 3000, 0);
    every_bit(x, 3000, 0, 12, "text 3 KB, no recovery data");
    every_bit(x, 3000, 5, 12, "text 3 KB, 5% recovery data");
    make_input(x, 9000, 2);
    every_bit(x, 9000, 0, 12, "binary 9 KB, 3 blocks");
    make_input(x, 2000, 1);
    every_bit(x, 2000, 0, 12, "random 2 KB (stored block)");
    make_input(x, 200000, 0);
    random_damage(x, 200000, "text 200 KB, 5% recovery");
    make_input(x, 150000, 2);
    random_damage(x, 150000, "binary 150 KB, 5% recovery");
    make_input(x, 100000, 0);
    heavy_damage(x, 100000, 12, 1u << 30, "bursts up to 1/3 file, 4 KB blocks", 1);
    make_input(x, 600000, 0);
    heavy_damage(x, 600000, 18, 4000, "bursts up to 4 KB, 256 KB blocks", 0);
    remove(TMP_IN);
    remove(TMP_PHX);
    remove(TMP_BAD);
    remove(TMP_OUT);
    free(x);
    printf(failures ? "SELF-HEALING TESTS FAILED\n" : "all self-healing tests passed\n");
    return failures ? 1 : 0;
}
