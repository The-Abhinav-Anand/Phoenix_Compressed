/*
 * explain.c - exam-style walkthrough, file analysis, heatmap and benchmark.
 */
#include "explain.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "block.h"
#include "context.h"
#include "huffman.h"
#include "util.h"

#define MAX_SYMS 256

typedef struct {
    char     name[24];
    uint64_t w;
} sym_t;

/* ========================== parsing input ================================ */

static int is_sep(char c)
{
    return c == ' ' || c == ',' || c == ';' || c == '\t' || c == '\n' || c == '\r';
}

/* Accepts "A:11, B:12", "A=11 B=12" or the exam style "A11 B12". */
static int parse_spec(const char *spec, sym_t *s, int max)
{
    const char *p = spec;
    int n = 0;
    while (*p) {
        char tok[64], *sep, *digits, *end;
        size_t len = 0, nl;
        unsigned long long v;
        while (*p && is_sep(*p)) p++;
        if (!*p) break;
        while (*p && !is_sep(*p)) {
            if (len < sizeof tok - 1) tok[len++] = *p;
            p++;
        }
        tok[len] = 0;
        if (n >= max) {
            phx_error("too many symbols (at most %d)", max);
            return -1;
        }
        sep = strpbrk(tok, ":=");
        if (sep) {
            nl = (size_t)(sep - tok);
            digits = sep + 1;
        } else {
            digits = tok + len;
            while (digits > tok && isdigit((unsigned char)digits[-1])) digits--;
            nl = (size_t)(digits - tok);
        }
        v = strtoull(digits, &end, 10);
        if (nl == 0 || end == digits || *end || v == 0) {
            phx_error("cannot read '%s' - write symbols like A:11 or A11 (frequency > 0)", tok);
            return -1;
        }
        if (nl > sizeof s[n].name - 1) nl = sizeof s[n].name - 1;
        memcpy(s[n].name, tok, nl);
        s[n].name[nl] = 0;
        s[n].w = (uint64_t)v;
        n++;
    }
    if (n == 0) phx_error("no symbols given");
    return n ? n : -1;
}

static void byte_name(char *out, size_t cap, int c)
{
    if (c == ' ') snprintf(out, cap, "SP");
    else if (c == '\n') snprintf(out, cap, "NL");
    else if (c == '\r') snprintf(out, cap, "CR");
    else if (c == '\t') snprintf(out, cap, "TAB");
    else if (c > 32 && c < 127) snprintf(out, cap, "%c", c);
    else snprintf(out, cap, "0x%02X", c);
}

static void byte_quoted(char *out, size_t cap, int c)
{
    if (c == ' ') snprintf(out, cap, "' '");
    else if (c == '\n') snprintf(out, cap, "\\n");
    else if (c == '\r') snprintf(out, cap, "\\r");
    else if (c == '\t') snprintf(out, cap, "\\t");
    else if (c > 32 && c < 127) snprintf(out, cap, "'%c'", c);
    else snprintf(out, cap, "0x%02X", c);
}

/* ========================== the walkthrough ============================== */

static void node_label(char *out, size_t cap, const huf_tree *t, const sym_t *s, int id)
{
    if (id < t->n) {
        size_t nl = strlen(s[id].name);
        if (nl && isdigit((unsigned char)s[id].name[nl - 1])) /* "x1:5", not "x15" */
            snprintf(out, cap, "%s:%llu", s[id].name, (unsigned long long)s[id].w);
        else
            snprintf(out, cap, "%s%llu", s[id].name, (unsigned long long)s[id].w);
    } else {
        snprintf(out, cap, "[%llu]", (unsigned long long)t->w[id]);
    }
}

static int lighter(const huf_tree *t, int a, int b)
{
    return t->w[a] < t->w[b] || (t->w[a] == t->w[b] && a < b);
}

static void joining_table(const huf_tree *t, const sym_t *s)
{
    int alive[2 * MAX_SYMS], na = t->n, i, j, k, width = 14;
    char lab[64], lab2[64], q[4096];

    /* first pass to find the width of the queue column */
    for (i = 0; i < t->n; i++) {
        node_label(lab, sizeof lab, t, s, i);
        width += (int)strlen(lab) + 1;
    }
    if (width > 60) width = 60;

    printf("%sJoining table%s (always join the two smallest; the smaller one goes left = 0)\n",
           col(C_BOLD), col(C_RESET));
    printf("  Step | %-*s | Two smallest       | New node\n", width, "Queue (sorted)");
    printf("  -----+-");
    for (i = 0; i < width; i++) putchar('-');
    printf("-+--------------------+---------\n");

    for (i = 0; i < t->n; i++) alive[i] = i;
    for (k = 0; k < t->n - 1; k++) {
        int id = t->n + k, a = t->left[id], b = t->right[id], tie = 0;
        size_t qn = 0;
        /* sort the current queue by (weight, age) */
        for (i = 1; i < na; i++) {
            int v = alive[i];
            for (j = i - 1; j >= 0 && lighter(t, v, alive[j]); j--) alive[j + 1] = alive[j];
            alive[j + 1] = v;
        }
        if (na >= 3 && t->w[alive[1]] == t->w[alive[2]]) tie = 1;
        for (i = 0; i < na && qn < sizeof q - 64; i++) {
            node_label(lab, sizeof lab, t, s, alive[i]);
            qn += (size_t)snprintf(q + qn, sizeof q - qn, "%s%s", i ? " " : "", lab);
        }
        node_label(lab, sizeof lab, t, s, a);
        node_label(lab2, sizeof lab2, t, s, b);
        {
            char pair[140];
            snprintf(pair, sizeof pair, "%s + %s", lab, lab2);
            printf("  %4d | %-*s | %-18s | %llu%s%s\n", k + 1, width, q, pair,
                   (unsigned long long)t->w[id], k == t->n - 2 ? " (root)" : "",
                   tie ? "  *tie" : "");
        }
        /* remove the two children, add the new node */
        for (i = 0, j = 0; i < na; i++)
            if (alive[i] != a && alive[i] != b) alive[j++] = alive[i];
        alive[j++] = id;
        na = j;
    }
}

static void collect_codes(const huf_tree *t, int node, char *path, int depth, char **codes)
{
    if (node < t->n) {
        path[depth] = 0;
        strcpy(codes[node], depth ? path : "0");
        return;
    }
    path[depth] = '0';
    collect_codes(t, t->left[node], path, depth + 1, codes);
    path[depth] = '1';
    collect_codes(t, t->right[node], path, depth + 1, codes);
}

static void draw_tree(const huf_tree *t, const sym_t *s, int node, char *prefix, size_t plen,
                      char **codes)
{
    int c;
    for (c = 0; c < 2; c++) {
        int ch = c ? t->right[node] : t->left[node];
        printf("%s %c-%d- ", prefix, c ? '`' : '|', c);
        if (ch < t->n) {
            printf("%s%s%s (%llu)  %s%s%s\n", col(C_BOLD), s[ch].name, col(C_RESET),
                   (unsigned long long)s[ch].w, col(C_CYAN), codes[ch], col(C_RESET));
        } else {
            printf("[%llu]\n", (unsigned long long)t->w[ch]);
            memcpy(prefix + plen, c ? "      " : " |    ", 7);
            draw_tree(t, s, ch, prefix, plen + 6, codes);
            prefix[plen] = 0;
        }
    }
}

/* leaves in left-to-right order */
static void leaf_order(const huf_tree *t, int node, int *out, int *k)
{
    if (node < t->n) {
        out[(*k)++] = node;
        return;
    }
    leaf_order(t, t->left[node], out, k);
    leaf_order(t, t->right[node], out, k);
}

static int walkthrough(const sym_t *s, int n, const unsigned char *text, size_t tlen,
                       const int *sym_of_byte)
{
    uint64_t w[MAX_SYMS], total = 0, bits = 0;
    huf_tree t;
    char **codes, *path, prefix[MAX_SYMS * 6 + 8];
    int i, order[MAX_SYMS], no = 0, fixed_bits = 0, maxlen = 4;
    double H = 0;

    memset(w, 0, sizeof w);
    for (i = 0; i < n; i++) {
        w[i] = s[i].w;
        total += s[i].w;
    }
    huf_tree_build(w, n, &t);
    codes = (char **)xmalloc(sizeof(char *) * (size_t)n);
    for (i = 0; i < n; i++) codes[i] = (char *)xcalloc((size_t)n + 2, 1);
    path = (char *)xcalloc((size_t)n + 2, 1);
    collect_codes(&t, t.root, path, 0, codes);

    printf("\n%sHuffman coding, step by step%s  (%d symbols, total frequency %llu)\n\n",
           col(C_BOLD), col(C_RESET), n, (unsigned long long)total);
    if (n >= 2) {
        joining_table(&t, s);
        printf("\n");
    }
    if (n <= 64) {
        printf("%sHuffman tree%s (left edge = 0, right edge = 1)\n", col(C_BOLD), col(C_RESET));
        printf("[%llu]\n", (unsigned long long)t.w[t.root]);
        prefix[0] = 0;
        if (n >= 2) draw_tree(&t, s, t.root, prefix, 0, codes);
        else printf(" `-0- %s (%llu)  0   (a single symbol still needs 1 bit)\n", s[0].name,
                    (unsigned long long)s[0].w);
        printf("\n");
    }

    for (i = 0; i < n; i++)
        if ((int)strlen(codes[i]) > maxlen) maxlen = (int)strlen(codes[i]);
    if (n >= 2) leaf_order(&t, t.root, order, &no);
    else order[no++] = 0;
    printf("%sCodes%s\n", col(C_BOLD), col(C_RESET));
    printf("  %-8s | %9s | %-*s | %4s | %11s\n", "Symbol", "Frequency", maxlen, "Code", "Bits",
           "Freq x Bits");
    for (i = 0; i < no; i++) {
        int id = order[i];
        uint64_t len = strlen(codes[id]);
        printf("  %-8s | %9llu | %-*s | %4llu | %11llu\n", s[id].name, (unsigned long long)s[id].w,
               maxlen, codes[id], (unsigned long long)len, (unsigned long long)(s[id].w * len));
        bits += s[id].w * len;
        H += (double)s[id].w * log2((double)total / (double)s[id].w);
    }
    printf("  %-8s | %9llu | %-*s | %4s | %11llu bits\n\n", "Total", (unsigned long long)total,
           maxlen, "", "", (unsigned long long)bits);

    while ((1 << fixed_bits) < n) fixed_bits++;
    if (fixed_bits == 0) fixed_bits = 1;
    printf("%sChecks%s\n", col(C_BOLD), col(C_RESET));
    printf("  root = %llu = sum of all frequencies %s\n", (unsigned long long)t.w[t.root],
           t.w[t.root] == total ? "(ok)" : "(MISMATCH)");
    if (n >= 2) printf("  %d symbols -> %d joins (always n - 1)\n", n, n - 1);
    printf("  fixed-length code: %d bits x %llu = %llu bits  ->  Huffman saves %.1f%%\n",
           fixed_bits, (unsigned long long)total, (unsigned long long)total * fixed_bits,
           100.0 * (1.0 - (double)bits / ((double)total * fixed_bits)));
    printf("  average code length %.3f bits/symbol, entropy %.3f -> efficiency %.1f%%\n",
           (double)bits / (double)total, H / (double)total,
           bits ? 100.0 * H / (double)bits : 100.0);
    printf("  ties are broken by age: the node created first is taken first\n"
           "  (a different tie choice can change codes, never the total bits)\n");

    if (text && tlen) {
        size_t k, shown = 0;
        printf("\n%sEncoded message%s\n  ", col(C_BOLD), col(C_RESET));
        for (k = 0; k < tlen && shown < 400; k++) {
            const char *c = codes[sym_of_byte[text[k]]];
            printf("%s%s", k ? " " : "", c);
            shown += strlen(c) + 1;
        }
        if (k < tlen) printf(" ...");
        printf("\n  %llu bits with Huffman vs %llu bits as 8-bit ASCII (%.1f%% of the size)\n",
               (unsigned long long)bits, (unsigned long long)tlen * 8,
               100.0 * (double)bits / ((double)tlen * 8.0));
    }

    for (i = 0; i < n; i++) free(codes[i]);
    free(codes);
    free(path);
    huf_tree_free(&t);
    return 0;
}

int explain_freqs(const char *spec)
{
    sym_t s[MAX_SYMS];
    int n = parse_spec(spec, s, MAX_SYMS);
    if (n < 0) return PHX_EUSAGE;
    return walkthrough(s, n, NULL, 0, NULL);
}

int explain_text(const char *text)
{
    sym_t s[MAX_SYMS];
    int id[256], n = 0, i;
    const unsigned char *p = (const unsigned char *)text;
    size_t len = strlen(text), k;
    if (!len) {
        phx_error("the text is empty");
        return PHX_EUSAGE;
    }
    for (i = 0; i < 256; i++) id[i] = -1;
    for (k = 0; k < len; k++) { /* symbols in order of first appearance */
        if (id[p[k]] < 0) {
            id[p[k]] = n;
            byte_name(s[n].name, sizeof s[n].name, p[k]);
            s[n].w = 0;
            n++;
        }
        s[id[p[k]]].w++;
    }
    return walkthrough(s, n, p, len, id);
}

/* ========================== file analysis ================================ */

static uint8_t *read_all(const char *path, size_t *n, size_t limit)
{
    FILE *f = phx_fopen(path, "rb");
    int64_t sz;
    uint8_t *buf;
    if (!f) {
        phx_error("cannot open '%s'", path);
        return NULL;
    }
    sz = phx_fsize(f);
    if (sz < 0) {
        fclose(f);
        phx_error("cannot read '%s'", path);
        return NULL;
    }
    if ((uint64_t)sz > limit) sz = (int64_t)limit;
    buf = (uint8_t *)xmalloc((size_t)sz + 1);
    *n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    return buf;
}

typedef struct {
    uint64_t classic, smart;  /* compressed bytes (payload + block headers) */
    double   tc, td;          /* compress / decompress seconds (smart)      */
    int      ok;
} measure;

static void measure_file(const uint8_t *x, size_t n, int block_log2, int level_mask, measure *m)
{
    size_t B = (size_t)1 << block_log2, p;
    uint8_t *pl = (uint8_t *)xmalloc(B), *out = (uint8_t *)xmalloc(B);
    block_dec *dec = bdec_new();
    int lv;
    memset(m, 0, sizeof *m);
    m->ok = 1;
    for (lv = 0; lv <= 1; lv++) {
        block_enc *e;
        uint64_t total = 16 + 30; /* file header + END record (approx.) */
        double t0;
        if (!(level_mask & (1 << lv))) continue;
        e = benc_new(B, lv);
        t0 = phx_now();
        for (p = 0; p < n; p += B) {
            size_t len = n - p < B ? n - p : B, plen;
            block_info bi;
            plen = benc_encode(e, x + p, len, pl, &bi);
            total += 30 + plen;
            if (lv == 1) {
                double t1 = phx_now(), dt;
                if (bdec_decode(dec, bi.type, pl, plen, out, len) || memcmp(out, x + p, len)) m->ok = 0;
                dt = phx_now() - t1;
                m->td += dt;
                t0 += dt; /* do not count decoding as compression time */
            }
        }
        if (lv == 0) m->classic = total;
        else {
            m->smart = total;
            m->tc = phx_now() - t0;
        }
        benc_free(e);
    }
    free(pl);
    free(out);
    bdec_free(dec);
}

/* one Huffman tree for the whole file, no length limit: the textbook result */
static uint64_t textbook_bytes(const uint8_t *x, size_t n)
{
    uint64_t cnt[256], bits = 0;
    uint64_t w[256];
    int sym[256], k = 0, i, depth[511];
    huf_tree t;
    size_t j;
    memset(cnt, 0, sizeof cnt);
    for (j = 0; j < n; j++) cnt[x[j]]++;
    for (i = 0; i < 256; i++)
        if (cnt[i]) {
            sym[k] = i;
            w[k++] = cnt[i];
        }
    if (k == 0) return 0;
    if (k == 1) return (n + 7) / 8 + 1;
    huf_tree_build(w, k, &t);
    huf_tree_depths(&t, depth);
    for (i = 0; i < k; i++) bits += w[i] * (uint64_t)depth[i];
    huf_tree_free(&t);
    (void)sym;
    return (bits + 7) / 8 + (uint64_t)k * 2; /* + a small table */
}

int explain_file(const char *path, int level, int block_log2)
{
    size_t n, B = (size_t)1 << block_log2, first;
    uint8_t *x = read_all(path, &n, (size_t)1 << 30), len0[256];
    double h0, h1, tbb;
    measure m;
    char sz[32];
    int distinct = 0, i, type;
    uint32_t cnt[256];
    block_enc *e;
    ctx_model model;
    block_info bi;

    if (!x) return PHX_EUSAGE;
    if (n == 0) {
        printf("'%s' is empty.\n", path);
        free(x);
        return PHX_OK;
    }
    memset(cnt, 0, sizeof cnt);
    {
        size_t j;
        for (j = 0; j < n; j++) cnt[x[j]]++;
    }
    for (i = 0; i < 256; i++) distinct += cnt[i] != 0;
    h0 = entropy0_bits(x, n) / (double)n;
    h1 = entropy_ctx_bits(x, n, 1) / (double)n;
    measure_file(x, n, block_log2, level > 0 ? 3 : 1, &m);

    printf("\n%s%s%s  %s, %d different byte values\n\n", col(C_BOLD), phx_basename(path),
           col(C_RESET), fmt_bytes(sz, n), distinct);
    printf("%sShannon limits%s\n", col(C_BOLD), col(C_RESET));
    printf("  order-0 entropy (best ANY classic Huffman can do)   %5.2f bits/byte  %5.1f%%\n", h0,
           100 * h0 / 8);
    printf("  order-1 entropy (if the previous byte is known)     %5.2f bits/byte  %5.1f%%\n", h1,
           100 * h1 / 8);
    printf("%sResults%s\n", col(C_BOLD), col(C_RESET));
    tbb = (double)textbook_bytes(x, n);
    printf("  textbook Huffman (one tree for the whole file)      %5.2f bits/byte  %5.1f%%\n",
           8.0 * tbb / (double)n, 100.0 * tbb / (double)n);
    printf("  Phoenix classic (one table per block)               %5.2f bits/byte  %5.1f%%\n",
           8.0 * (double)m.classic / (double)n, 100.0 * (double)m.classic / (double)n);
    if (level > 0) {
        printf("  %sPhoenix context-aware%s                               %5.2f bits/byte  %5.1f%%",
               col(C_GREEN), col(C_RESET), 8.0 * (double)m.smart / (double)n,
               100.0 * (double)m.smart / (double)n);
        if ((double)m.smart * 8 < h0 * (double)n) printf("  <- below the order-0 limit");
        printf("\n");
    }

    /* look inside the first block */
    first = n < B ? n : B;
    e = benc_new(B, level);
    type = benc_plan(e, x, first, len0, &model, &bi);
    if (type == BT_RLE) {
        printf("\nThe first block is one byte repeated - stored as 'RLE' in 1 byte.\n");
    } else {
        int order[256], k = 0, j;
        char q[32];
        uint64_t tot = first;
        for (i = 0; i < 256; i++) cnt[i] = 0;
        for (j = 0; j < (int)first; j++) cnt[x[j]]++;
        for (i = 0; i < 256; i++)
            if (cnt[i]) order[k++] = i;
        for (i = 1; i < k; i++) { /* by frequency */
            int v = order[i];
            for (j = i - 1; j >= 0 && cnt[order[j]] < cnt[v]; j--) order[j + 1] = order[j];
            order[j + 1] = v;
        }
        printf("\n%sMost common bytes%s (classic Huffman code lengths)\n", col(C_BOLD), col(C_RESET));
        for (i = 0; i < k && i < 10; i++) {
            int bar = (int)(40.0 * cnt[order[i]] / (double)cnt[order[0]]), b;
            byte_quoted(q, sizeof q, order[i]);
            printf("  %-5s %5.1f%%  %2d bits  ", q, 100.0 * cnt[order[i]] / (double)tot, len0[order[i]]);
            for (b = 0; b < bar / 2; b++) putchar('#');
            printf("\n");
        }
        if (type == BT_CTX) {
            /* contexts where the context codebook saves the most bits */
            uint32_t (*H)[256] = (uint32_t(*)[256])xcalloc(256 * 256, sizeof(uint32_t));
            double save[256];
            int ctxs[256], nc = 0, c, s;
            size_t d = (size_t)model.dist;
            for (j = 0; j < (int)first; j++) H[CTX_AT(x, (size_t)j, d)][x[j]]++;
            for (c = 0; c < 256; c++) {
                double a = 0, bb = 0;
                for (s = 0; s < 256; s++) {
                    a += (double)H[c][s] * len0[s];
                    bb += (double)H[c][s] * model.len[model.map[c]][s];
                }
                save[c] = a - bb;
                if (a > 0) ctxs[nc++] = c;
            }
            for (i = 1; i < nc; i++) {
                int v = ctxs[i];
                for (j = i - 1; j >= 0 && save[ctxs[j]] < save[v]; j--) ctxs[j + 1] = ctxs[j];
                ctxs[j + 1] = v;
            }
            if (model.dist == 1)
                printf("\n%sWhere context helps%s (context = the previous byte, %d codebooks in this block)\n",
                       col(C_BOLD), col(C_RESET), model.k);
            else
                printf("\n%sWhere context helps%s (context = the byte %d positions back, %d codebooks)\n",
                       col(C_BOLD), col(C_RESET), model.dist, model.k);
            for (i = 0; i < nc && i < 8 && save[ctxs[i]] > 0; i++) {
                /* show the follower that contributes most to the saving */
                int cc = ctxs[i], top = -1;
                uint32_t ct = 0;
                double bestc = 0;
                char qc[16], qs[16];
                for (s = 0; s < 256; s++) {
                    double gain = (double)H[cc][s] * ((double)len0[s] - model.len[model.map[cc]][s]);
                    ct += H[cc][s];
                    if (H[cc][s] && (top < 0 || gain > bestc)) { bestc = gain; top = s; }
                }
                byte_quoted(qc, sizeof qc, cc);
                byte_quoted(qs, sizeof qs, top);
                if (model.dist == 1) printf("  after %-5s next %-5s", qc, qs);
                else printf("  byte[-%d] = %-5s -> %-5s", model.dist, qc, qs);
                printf(" (%3.0f%% of the time) costs %2d bit%s instead of %2d"
                       "   context saves %s\n", 100.0 * H[cc][top] / (double)ct,
                       model.len[model.map[cc]][top], model.len[model.map[cc]][top] == 1 ? " " : "s",
                       len0[top], fmt_bytes(q, (uint64_t)(save[cc] / 8)));
            }
            free(H);
        } else if (level > 0) {
            printf("\nContext modelling did not pay off for this data, so classic Huffman "
                   "(or raw storage) is used.\n");
        }
    }
    benc_free(e);
    free(x);
    return PHX_OK;
}

/* ========================== heatmap ====================================== */

static int bucket(int bits)
{
    return bits <= 1 ? 0 : bits <= 3 ? 1 : bits <= 5 ? 2 : bits <= 7 ? 3 : 4;
}

int heatmap(const char *path, const char *html_out, size_t max_show, int level, int block_log2)
{
    static const char *ansi[5] = { "\x1b[30;102m", "\x1b[30;42m", "\x1b[30;43m", "\x1b[30;101m",
                                   "\x1b[97;45m" };
    static const char *html[5] = { "#b9f6ca", "#69f0ae", "#ffe57f", "#ff8a80", "#ea80fc" };
    size_t n, B = (size_t)1 << block_log2, p, i, shown;
    uint8_t *x = read_all(path, &n, (size_t)1 << 30), *cost;
    uint64_t total_bits = 0;
    block_enc *e;
    char sz[32];

    if (!x) return PHX_EUSAGE;
    cost = (uint8_t *)xmalloc(n ? n : 1);
    e = benc_new(B, level);
    for (p = 0; p < n; p += B) {
        block_info bi;
        size_t len = n - p < B ? n - p : B;
        block_costs(e, x + p, len, cost + p, &bi);
    }
    benc_free(e);
    for (i = 0; i < n; i++) total_bits += cost[i];
    shown = n < max_show ? n : max_show;

    if (html_out) {
        /* The page carries the text and one hex digit of cost per byte; a few
         * lines of JavaScript turn them into coloured spans with tooltips.
         * That keeps the file about twice the size of the text. */
        FILE *f = phx_fopen(html_out, "wb");
        size_t a;
        if (!f) {
            phx_error("cannot create '%s'", html_out);
            free(x);
            free(cost);
            return PHX_EUSAGE;
        }
        fprintf(f, "<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\"><title>Phoenix heatmap - %s"
                   "</title>\n<style>body{font-family:system-ui,sans-serif;margin:24px;color:#222}"
                   "pre{font:13px/1.5 ui-monospace,Consolas,monospace;white-space:pre-wrap;"
                   "word-break:break-all;border:1px solid #ddd;padding:12px;border-radius:8px}"
                   ".k span{padding:2px 8px;margin-right:6px;border-radius:4px}</style></head><body>\n",
                phx_basename(path));
        fprintf(f, "<h2>Bit-cost heatmap: %s</h2>\n<p>%s, %s Huffman: %.2f bits per byte on average "
                   "(%.1f%% of the original, without table overhead). Each character is coloured by "
                   "the number of bits its code takes; hover to see it.</p>\n",
                phx_basename(path), fmt_bytes(sz, n), level ? "context-aware" : "classic",
                n ? (double)total_bits / (double)n : 0.0,
                n ? 100.0 * (double)total_bits / (8.0 * (double)n) : 0.0);
        fprintf(f, "<p class=\"k\"><span style=\"background:%s\">0-1 bit</span><span style=\"background:%s\">2-3"
                   "</span><span style=\"background:%s\">4-5</span><span style=\"background:%s\">6-7</span>"
                   "<span style=\"background:%s\">8+ bits</span></p>\n<pre id=\"t\"></pre>\n%s<script>\nvar T=\"",
                html[0], html[1], html[2], html[3], html[4],
                shown < n ? "<p>(only the beginning of the file is shown)</p>\n" : "");
        for (a = 0; a < shown; a++) {
            int c = x[a];
            if (c == '\r') continue;
            if (c == '\n') fputs("\\n", f);
            else if (c == '\t') fputs("\\t", f);
            else if (c == '"' || c == '\\') fprintf(f, "\\%c", c);
            else if (c == '<') fputs("\\u003c", f);
            else if (c >= 32 && c < 127) fputc(c, f);
            else fputs("\\u00b7", f);
        }
        fputs("\";\nvar C=\"", f);
        for (a = 0; a < shown; a++)
            if (x[a] != '\r') fputc("0123456789abcdef"[cost[a] & 15], f);
        fputs("\";\nvar col=[\"#b9f6ca\",\"#69f0ae\",\"#ffe57f\",\"#ff8a80\",\"#ea80fc\"];\n"
              "function bk(b){return b<=1?0:b<=3?1:b<=5?2:b<=7?3:4;}\n"
              "var pre=document.getElementById(\"t\"),fr=document.createDocumentFragment(),i=0;\n"
              "while(i<T.length){var j=i;while(j<T.length&&C[j]===C[i])j++;var b=parseInt(C[i],16),"
              "s=document.createElement(\"span\");s.textContent=T.substring(i,j);"
              "s.style.background=col[bk(b)];s.title=b+(b==1?\" bit\":\" bits\");fr.appendChild(s);i=j;}\n"
              "pre.appendChild(fr);\n</script>\n</body></html>\n", f);
        if (fclose(f)) {
            phx_error("could not write '%s'", html_out);
            free(x);
            free(cost);
            return PHX_EUSAGE;
        }
        printf("Heatmap written to %s (open it in a browser)\n", html_out);
    } else {
        /* print line by line; without colours a second row shows the bits */
        size_t a = 0;
        int width = 0;
        printf("%sBit-cost heatmap%s of %s (%s Huffman, %.2f bits/byte on average)\n", col(C_BOLD),
               col(C_RESET), phx_basename(path), level ? "context-aware" : "classic",
               n ? (double)total_bits / (double)n : 0.0);
        if (phx_color)
            printf("legend: %s 0-1 %s %s 2-3 %s %s 4-5 %s %s 6-7 %s %s 8+ %s bits\n\n", ansi[0],
                   col(C_RESET), ansi[1], col(C_RESET), ansi[2], col(C_RESET), ansi[3], col(C_RESET),
                   ansi[4], col(C_RESET));
        else
            printf("(no colours: the digit under each character is its cost in bits, + = 10 or more)\n\n");
        while (a < shown) {
            size_t idx[100], k = 0, z;
            /* collect one screen line: up to 100 visible characters */
            while (a < shown && k < 100) {
                if (x[a] == '\n') { a++; break; }
                if (x[a] == '\r' && a + 1 < shown && x[a + 1] == '\n') { a++; continue; }
                idx[k++] = a++;
            }
            for (z = 0; z < k; z++) {
                int c = x[idx[z]];
                if (phx_color) printf("%s", ansi[bucket(cost[idx[z]])]);
                putchar(c >= 32 && c < 127 ? c : (c == '\t' ? ' ' : '.'));
            }
            printf("%s\n", phx_color ? col(C_RESET) : "");
            if (!phx_color && k) {
                for (z = 0; z < k; z++) putchar(cost[idx[z]] >= 10 ? '+' : '0' + cost[idx[z]]);
                printf("\n");
            }
            width++;
        }
        (void)width;
        if (shown < n) printf("... (%s more; use --bytes N or --html FILE to see more)\n",
                              fmt_bytes(sz, n - shown));
    }
    free(x);
    free(cost);
    return PHX_OK;
}

/* ========================== benchmark ==================================== */

int bench(int nfiles, const char *const *files, int block_log2)
{
    int i, below = 0, ok_files = 0;
    double sum_classic = 0, sum_smart = 0;
    printf("%-18s %10s %9s %10s %9s %9s %10s %11s\n", "file", "size", "order-0", "textbook",
           "classic", "Phoenix", "vs text", "speed c/d");
    printf("%-18s %10s %9s %10s %9s %9s %10s %11s\n", "", "", "limit", "Huffman", "(block)",
           "context", "book", "MB/s");
    for (i = 0; i < nfiles; i++) {
        size_t n;
        uint8_t *x = read_all(files[i], &n, (size_t)1 << 30);
        measure m;
        double h0, tb;
        char sz[32], name[19];
        if (!x) continue;
        if (n == 0) {
            free(x);
            continue;
        }
        h0 = entropy0_bits(x, n) / 8.0 / (double)n;
        tb = (double)textbook_bytes(x, n) / (double)n;
        measure_file(x, n, block_log2, 3, &m);
        snprintf(name, sizeof name, "%s", phx_basename(files[i]));
        printf("%-18s %10s %8.1f%% %9.1f%% %8.1f%% %s%8.1f%%%s %9.1f%% %5.0f/%-5.0f%s\n", name,
               fmt_bytes(sz, n), 100 * h0, 100 * tb, 100.0 * (double)m.classic / (double)n,
               col(C_GREEN), 100.0 * (double)m.smart / (double)n, col(C_RESET),
               100.0 * ((double)m.smart / (double)n - tb) / tb,
               m.tc > 0 ? (double)n / m.tc / 1e6 : 0, m.td > 0 ? (double)n / m.td / 1e6 : 0,
               m.ok ? "" : "  ROUND-TRIP FAILED");
        if ((double)m.smart / (double)n < h0) below++;
        sum_classic += (double)m.classic;
        sum_smart += (double)m.smart;
        ok_files++;
        free(x);
    }
    if (ok_files) {
        printf("\nAcross all files Phoenix context-aware is %.1f%% smaller than Phoenix classic.\n",
               100.0 * (1.0 - sum_smart / sum_classic));
        printf("It went below the order-0 entropy limit (the best possible for classic Huffman) on %d of %d file%s.\n",
               below, ok_files, ok_files == 1 ? "" : "s");
    }
    return ok_files ? PHX_OK : PHX_EUSAGE;
}
