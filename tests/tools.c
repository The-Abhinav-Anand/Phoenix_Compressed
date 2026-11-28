/*
 * tools.c - helpers for tests/run_tests.sh (portable, no shell tricks needed)
 *   tools gen KIND SIZE SEED OUT   write test data of a given kind
 *   tools same A B                 exit 0 if two files are identical
 * Kinds: random text words zeros onebyte twosym skewed rgb wav records binary
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned long long st;
static unsigned rnd(unsigned n)
{
    unsigned long long z = (st += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return (unsigned)((z ^ (z >> 31)) % n);
}

static int gen(const char *kind, long n, const char *out)
{
    static const char *words[] = { "the", "of", "and", "to", "in", "a", "is", "that", "for", "it",
                                   "Huffman", "tree", "code", "bit", "file", "data", "phoenix",
                                   "compress", "heap", "node", "queue", "frequency", "symbol" };
    FILE *f = fopen(out, "wb");
    long i;
    int v[4] = { 40, 120, 200, 90 };
    if (!f) return 1;
    for (i = 0; i < n; i++) {
        int c;
        if (!strcmp(kind, "random")) c = (int)rnd(256);
        else if (!strcmp(kind, "zeros")) c = 0;
        else if (!strcmp(kind, "onebyte")) c = 'A';
        else if (!strcmp(kind, "twosym")) c = rnd(10) ? 'x' : 'y';
        else if (!strcmp(kind, "skewed")) c = rnd(100) < 90 ? 0 : (int)rnd(256);
        else if (!strcmp(kind, "rgb")) { /* image-like: channels drift slowly */
            int ch = (int)(i % 3);
            v[ch] = (v[ch] + (int)rnd(7) - 3) & 255;
            c = v[ch];
        } else if (!strcmp(kind, "wav")) { /* 16-bit little-endian sine-ish samples */
            static int s = 0, ds = 37;
            if (i % 2 == 0) {
                s += ds;
                if (s > 20000 || s < -20000) ds = -ds;
                c = (s + (int)rnd(64)) & 255;
            } else c = ((s + 32768) >> 8) & 255;
        } else if (!strcmp(kind, "records")) { /* fixed 24-byte records */
            static char rec[32];
            if (i % 24 == 0) {
                long k = i / 24;
                snprintf(rec, sizeof rec, "ID:%04ld %-12.12s %02u\n", k % 10000,
                         words[k % (long)(sizeof words / sizeof words[0])], rnd(100));
            }
            c = (unsigned char)rec[i % 24];
        } else if (!strcmp(kind, "binary")) c = (i % 512 < 64) ? 0 : (int)(rnd(4) ? rnd(16) : rnd(256));
        else { /* text */
            static const char *w = NULL;
            if (!w || !*w) {
                w = words[rnd(sizeof words / sizeof words[0])];
                c = rnd(12) ? ' ' : (rnd(3) ? '\n' : '.');
                if (i == 0) c = 'T';
            } else c = *w++;
        }
        fputc(c, f);
    }
    return fclose(f) ? 1 : 0;
}

static int same(const char *a, const char *b)
{
    FILE *x = fopen(a, "rb"), *y = fopen(b, "rb");
    int c, d, r = 0;
    if (!x || !y) return 2;
    do {
        c = fgetc(x);
        d = fgetc(y);
        if (c != d) { r = 1; break; }
    } while (c != EOF);
    fclose(x);
    fclose(y);
    return r;
}

int main(int argc, char **argv)
{
    if (argc == 6 && !strcmp(argv[1], "gen")) {
        st = (unsigned long long)strtoull(argv[4], NULL, 10);
        return gen(argv[2], atol(argv[3]), argv[5]);
    }
    if (argc == 4 && !strcmp(argv[1], "same")) return same(argv[2], argv[3]);
    fprintf(stderr, "usage: tools gen KIND SIZE SEED OUT | tools same A B\n");
    return 2;
}
