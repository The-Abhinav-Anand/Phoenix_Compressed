/*
 * context.c - choosing the context distance and clustering contexts.
 *
 * Cost model used while clustering (in bits):
 *     cost(cluster) = entropy of its symbols + size of its code-length table
 * Merging clusters A and B changes the total by
 *     delta = cost(A+B) - cost(A) - cost(B)
 * Entropy always gets a little worse when merging, but one table disappears,
 * so early merges are often negative (they pay for themselves). All pair
 * deltas live in a min-heap; we repeatedly pop the cheapest merge.
 */
#include "context.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "bitio.h"
#include "huffman.h"
#include "util.h"

#define HDR_BITS (8 + CTX_K_BITS) /* distance + (k - 1) */
#define INF_COST 1e300
#ifndef CTX_INIT_CLUSTERS
#define CTX_INIT_CLUSTERS 64 /* starting clusters at the normal level */
#endif

typedef struct {
    double   delta;
    int      a, b;           /* cluster ids, a < b              */
    uint32_t va, vb;         /* versions when the pair was made */
} pair_t;

struct ctx_work {
    double    gam[257];      /* gamma_bits(g) + 4: cost of one table entry */
    double   *flog;          /* flog[x] = x * log2(x)            */
    uint32_t  flog_n;
    uint32_t (*H)[256];      /* H[c][s]: symbol s after context c */
    uint32_t (*CH)[256];     /* cluster histograms                */
    uint32_t  tot[256], ctot[256];
    double    cost[256];
    uint32_t  ver[256];
    int       alive[256], parent[256];
    pair_t   *heap;
    int       nheap, heapcap;
    int       mrg_a[256], mrg_b[256];
    /* sparse copy of H for fast exact costing: per active context a list */
    int       sp_off[257];
    uint8_t  *sp_sym;
    uint32_t *sp_cnt;
};

/* ---------------------------------------------------------------- utils -- */

static double F(const ctx_work *w, uint32_t x)
{
    return x <= w->flog_n ? w->flog[x] : (double)x * log2((double)x);
}

static unsigned map_width(int k)
{
    unsigned b = 0;
    while ((1 << b) < k) b++;
    return b;
}

ctx_work *ctx_work_new(size_t max_block)
{
    ctx_work *w = (ctx_work *)xcalloc(1, sizeof *w);
    uint32_t i;
    /* small table (fits in cache); larger counts fall back to log2() */
    w->flog_n = (uint32_t)(max_block < 65536 ? max_block : 65536);
    w->flog = (double *)xmalloc(sizeof(double) * ((size_t)w->flog_n + 1));
    w->flog[0] = 0.0;
    for (i = 1; i <= w->flog_n; i++) w->flog[i] = (double)i * log2((double)i);
    for (i = 0; i <= 256; i++) w->gam[i] = i ? gamma_bits(i) + 4.0 : 0.0;
    w->H = (uint32_t(*)[256])xmalloc(sizeof(uint32_t) * 256 * 256);
    w->CH = (uint32_t(*)[256])xmalloc(sizeof(uint32_t) * 256 * 256);
    w->heapcap = 256 * 256 + 256;
    w->heap = (pair_t *)xmalloc(sizeof(pair_t) * (size_t)w->heapcap);
    w->sp_sym = (uint8_t *)xmalloc(65536);
    w->sp_cnt = (uint32_t *)xmalloc(sizeof(uint32_t) * 65536);
    return w;
}

void ctx_work_free(ctx_work *w)
{
    if (!w) return;
    free(w->flog);
    free(w->H);
    free(w->CH);
    free(w->heap);
    free(w->sp_sym);
    free(w->sp_cnt);
    free(w);
}

/* H[c][s] for context distance d. The first d bytes of every segment use
 * context 0 - exactly the rule the coder uses (CTX_AT). */
static void build_hist(uint32_t (*H)[256], uint32_t *tot, const uint8_t *x, size_t n, int d)
{
    size_t i, s0;
    memset(H, 0, sizeof(uint32_t) * 256 * 256);
    for (s0 = 0; s0 < n; s0 += SEG_SIZE) {
        size_t end = n - s0 < SEG_SIZE ? n : s0 + SEG_SIZE;
        size_t lim = s0 + (size_t)d < end ? s0 + (size_t)d : end;
        for (i = s0; i < lim; i++) H[0][x[i]]++;
        for (; i < end; i++) H[x[i - (size_t)d]][x[i]]++;
    }
    for (i = 0; i < 256; i++) {
        uint32_t t = 0;
        int s;
        for (s = 0; s < 256; s++) t += H[i][s];
        tot[i] = t;
    }
}

/* cost(cluster) = entropy of its symbols + bits of its code-length table
 * (the table size depends only on which symbols are used). */
static double cluster_cost(const ctx_work *w, const uint32_t *h, uint32_t total)
{
    double e = F(w, total) + 8;
    int s, prev = -1;
    for (s = 0; s < 256; s++)
        if (h[s]) {
            e += w->gam[s - prev] - F(w, h[s]);
            prev = s;
        }
    return e;
}

static double merged_cost(const ctx_work *w, const uint32_t *a, const uint32_t *b, uint32_t total)
{
    double e = F(w, total) + 8;
    int s, prev = -1;
    for (s = 0; s < 256; s++) {
        uint32_t u = a[s] + b[s];
        if (u) {
            e += w->gam[s - prev] - F(w, u);
            prev = s;
        }
    }
    return e;
}

/* ------------------------------------------------------------ the heap -- */

static int pair_less(const pair_t *p, const pair_t *q)
{
    if (p->delta != q->delta) return p->delta < q->delta;
    if (p->a != q->a) return p->a < q->a;
    return p->b < q->b;
}

static void pq_push(ctx_work *w, const pair_t *p)
{
    int i = w->nheap++;
    w->heap[i] = *p;
    while (i > 0) {
        int up = (i - 1) / 2;
        pair_t tmp;
        if (!pair_less(&w->heap[i], &w->heap[up])) break;
        tmp = w->heap[i]; w->heap[i] = w->heap[up]; w->heap[up] = tmp;
        i = up;
    }
}

static pair_t pq_pop(ctx_work *w)
{
    pair_t top = w->heap[0];
    int i = 0;
    w->heap[0] = w->heap[--w->nheap];
    for (;;) {
        int l = 2 * i + 1, r = l + 1, m = i;
        pair_t tmp;
        if (l < w->nheap && pair_less(&w->heap[l], &w->heap[m])) m = l;
        if (r < w->nheap && pair_less(&w->heap[r], &w->heap[m])) m = r;
        if (m == i) break;
        tmp = w->heap[i]; w->heap[i] = w->heap[m]; w->heap[m] = tmp;
        i = m;
    }
    return top;
}

static void push_pair(ctx_work *w, int a, int b)
{
    pair_t p;
    if (a > b) { int t = a; a = b; b = t; }
    p.a = a;
    p.b = b;
    p.va = w->ver[a];
    p.vb = w->ver[b];
    p.delta = merged_cost(w, w->CH[a], w->CH[b], w->ctot[a] + w->ctot[b]) - w->cost[a] - w->cost[b];
    if (w->nheap < w->heapcap) pq_push(w, &p);
}

/* ------------------------------------------------- exact model costing -- */

static void build_sparse(ctx_work *w, const int *act, int A)
{
    int i, s, k = 0;
    for (i = 0; i < A; i++) {
        const uint32_t *h = w->H[act[i]];
        w->sp_off[i] = k;
        for (s = 0; s < 256; s++)
            if (h[s]) {
                w->sp_sym[k] = (uint8_t)s;
                w->sp_cnt[k] = h[s];
                k++;
            }
    }
    w->sp_off[A] = k;
}

/* bits for coding context #i with code lengths `len` (INF if impossible) */
static double ctx_bits_with(const ctx_work *w, int i, const uint8_t *len, double limit)
{
    double bits = 0;
    int j;
    for (j = w->sp_off[i]; j < w->sp_off[i + 1]; j++) {
        uint8_t L = len[w->sp_sym[j]];
        if (!L) return INF_COST;
        bits += (double)w->sp_cnt[j] * L;
        if (bits >= limit) return bits;
    }
    return bits;
}

uint64_t ctx_header_bits(const ctx_model *m)
{
    uint64_t bits = HDR_BITS + 256u * map_width(m->k);
    int k;
    for (k = 0; k < m->k; k++) bits += huf_table_bits(m->len[k]);
    return bits;
}

/* Rebuild cluster histograms + code lengths from m->map, drop empty
 * clusters, and return the exact payload size in bits. */
static uint64_t rebuild_model(ctx_work *w, const int *act, int A, ctx_model *m)
{
    int i, k, s, newid[CTX_MAX_K], nk = 0;
    uint64_t bits = 0;
    for (k = 0; k < m->k; k++) memset(w->CH[k], 0, sizeof(uint32_t) * 256);
    for (i = 0; i < A; i++) {
        uint32_t *dst = w->CH[m->map[act[i]]];
        const uint32_t *src = w->H[act[i]];
        for (s = 0; s < 256; s++) dst[s] += src[s];
    }
    for (k = 0; k < m->k; k++) {
        uint32_t t = 0;
        for (s = 0; s < 256; s++) t += w->CH[k][s];
        newid[k] = t ? nk++ : -1;
    }
    if (nk != m->k) { /* compact away empty clusters */
        for (k = 0; k < m->k; k++)
            if (newid[k] >= 0 && newid[k] != k)
                memcpy(w->CH[newid[k]], w->CH[k], sizeof(uint32_t) * 256);
        for (i = 0; i < 256; i++) {
            int id = newid[m->map[i]];
            m->map[i] = (uint8_t)(id < 0 ? 0 : id);
        }
        m->k = nk;
    }
    for (k = 0; k < m->k; k++) huf_build_lengths(w->CH[k], m->len[k]);
    for (i = 0; i < A; i++) bits += (uint64_t)ctx_bits_with(w, i, m->len[m->map[act[i]]], INF_COST);
    return bits + ctx_header_bits(m);
}

/* --------------------------------------------------------- clustering -- */

static void cluster_distance(ctx_work *w, const uint8_t *x, size_t n, int d, int iters,
                             int max_init, ctx_model *out)
{
    int act[256], owner[256], A = 0, C, i, j, K, step = 0, best_step = -1, it;
    double T = HDR_BITS, best_T = INF_COST;
    ctx_model m, best;

    build_hist(w->H, w->tot, x, n, d);
    for (i = 0; i < 256; i++)
        if (w->tot[i]) act[A++] = i;

    /* Initial clusters. Normally every active context is its own cluster.
     * With very many contexts (binary data) only the max_init busiest ones
     * start a cluster; each remaining context joins the cluster where it
     * costs the least. This keeps the number of pairs (C^2/2) manageable. */
    if (A <= max_init) {
        C = A;
        for (i = 0; i < A; i++) {
            owner[i] = i;
            memcpy(w->CH[i], w->H[act[i]], sizeof(uint32_t) * 256);
            w->ctot[i] = w->tot[act[i]];
        }
    } else {
        int ord[256];
        for (i = 0; i < A; i++) ord[i] = i;
        for (i = 1; i < A; i++) { /* sort by number of occurrences, descending */
            int v = ord[i];
            for (j = i - 1; j >= 0 && w->tot[act[ord[j]]] < w->tot[act[v]]; j--) ord[j + 1] = ord[j];
            ord[j + 1] = v;
        }
        C = max_init;
        for (i = 0; i < C; i++) {
            owner[ord[i]] = i;
            memcpy(w->CH[i], w->H[act[ord[i]]], sizeof(uint32_t) * 256);
            w->ctot[i] = w->tot[act[ord[i]]];
            w->cost[i] = cluster_cost(w, w->CH[i], w->ctot[i]);
        }
        for (i = C; i < A; i++) {
            const uint32_t *h = w->H[act[ord[i]]];
            uint32_t t = w->tot[act[ord[i]]];
            double own = cluster_cost(w, h, t), bd = INF_COST;
            int bj = 0, s;
            for (j = 0; j < C; j++) {
                double dl = merged_cost(w, w->CH[j], h, w->ctot[j] + t) - w->cost[j] - own;
                if (dl < bd) { bd = dl; bj = j; }
            }
            for (s = 0; s < 256; s++) w->CH[bj][s] += h[s];
            w->ctot[bj] += t;
            w->cost[bj] = cluster_cost(w, w->CH[bj], w->ctot[bj]);
            owner[ord[i]] = bj;
        }
    }
    for (i = 0; i < C; i++) {
        w->cost[i] = cluster_cost(w, w->CH[i], w->ctot[i]);
        w->ver[i] = 0;
        w->alive[i] = 1;
        T += w->cost[i];
    }
    K = C;
    T += 256.0 * map_width(K);
    if (K <= CTX_MAX_K) { best_T = T; best_step = 0; }

    w->nheap = 0;
    for (i = 0; i < C; i++)
        for (j = i + 1; j < C; j++) push_pair(w, i, j);

    /* greedy agglomerative merging; remember the best point with K <= max */
    while (K > 1 && w->nheap > 0) {
        pair_t p = pq_pop(w);
        int a = p.a, b = p.b, s;
        double old;
        if (!w->alive[a] || !w->alive[b] || p.va != w->ver[a] || p.vb != w->ver[b]) continue;
        /* Below the cluster limit, a merge can only pay off through a narrower
         * context map (256 bits per halving), so stop once merges get costly. */
        if (K <= CTX_MAX_K && p.delta > 512.0) break;
        old = w->cost[a] + w->cost[b];
        for (s = 0; s < 256; s++) w->CH[a][s] += w->CH[b][s];
        w->ctot[a] += w->ctot[b];
        w->cost[a] = cluster_cost(w, w->CH[a], w->ctot[a]);
        w->alive[b] = 0;
        w->ver[a]++;
        w->mrg_a[step] = a;
        w->mrg_b[step] = b;
        step++;
        T += w->cost[a] - old + 256.0 * ((double)map_width(K - 1) - (double)map_width(K));
        K--;
        if (K <= CTX_MAX_K && T < best_T) { best_T = T; best_step = step; }
        for (j = 0; j < C; j++)
            if (w->alive[j] && j != a) push_pair(w, a, j);
    }

    /* replay the first best_step merges to get the chosen partition */
    for (i = 0; i < C; i++) w->parent[i] = i;
    for (i = 0; i < best_step; i++) w->parent[w->mrg_b[i]] = w->mrg_a[i];
    memset(&m, 0, sizeof m);
    m.dist = d;
    {
        int id[256], r;
        for (i = 0; i < C; i++) id[i] = -1;
        m.k = 0;
        for (i = 0; i < A; i++) {
            r = owner[i];
            while (w->parent[r] != r) r = w->parent[r];
            if (id[r] < 0) id[r] = m.k++;
            m.map[act[i]] = (uint8_t)id[r];
        }
    }
    if (m.k > CTX_MAX_K) { /* cannot happen: best_step guarantees K <= max */
        out->k = 0;
        out->bits = UINT64_MAX;
        return;
    }

    /* k-means style polishing with exact (integer) Huffman code lengths */
    build_sparse(w, act, A);
    m.bits = rebuild_model(w, act, A, &m);
    best = m;
    for (it = 0; it < iters && m.k > 1; it++) {
        int changed = 0, k;
        for (i = 0; i < A; i++) {
            int cur = m.map[act[i]], bk = cur;
            double bc = ctx_bits_with(w, i, m.len[cur], INF_COST);
            for (k = 0; k < m.k; k++) {
                double c;
                if (k == cur) continue;
                c = ctx_bits_with(w, i, m.len[k], bc);
                if (c < bc) { bc = c; bk = k; }
            }
            if (bk != cur) { m.map[act[i]] = (uint8_t)bk; changed = 1; }
        }
        if (!changed) break;
        m.bits = rebuild_model(w, act, A, &m);
        if (m.bits < best.bits) best = m;
    }
    *out = best;
}

/* ------------------------------------------------ choosing the distance -- */

/* Most "self-similar" distance in 5..255 (e.g. 3 for RGB pixels, the record
 * length for fixed-width tables), from a sample of byte equalities. */
static int detect_stride(const uint8_t *x, size_t n)
{
    uint32_t eq[CTX_MAX_DIST + 1], best = 0;
    size_t i, step;
    int d, pick = 0;
    if (n < 4 * CTX_MAX_DIST) return 0;
    memset(eq, 0, sizeof eq);
    step = (n - CTX_MAX_DIST) / 8192;
    if (step < 1) step = 1;
    for (i = CTX_MAX_DIST; i < n; i += step)
        for (d = 1; d <= CTX_MAX_DIST; d++) eq[d] += x[i] == x[i - (size_t)d];
    for (d = 5; d <= CTX_MAX_DIST; d++)
        if (eq[d] > best) best = eq[d];
    for (d = 5; d <= CTX_MAX_DIST; d++)
        if (eq[d] * 100u >= best * 97u) { pick = d; break; } /* smallest near-best */
    return best > 0 ? pick : 0;
}

/* Conditional entropy (bits) of the current histogram; *nnz receives the
 * number of distinct (context, symbol) pairs - a measure of model size. */
static double cond_entropy(ctx_work *w, double *nnz)
{
    double bits = 0, pairs = 0;
    int c, s;
    for (c = 0; c < 256; c++) {
        if (!w->tot[c]) continue;
        bits += F(w, w->tot[c]);
        for (s = 0; s < 256; s++)
            if (w->H[c][s]) {
                bits -= F(w, w->H[c][s]);
                pairs += 1;
            }
    }
    *nnz = pairs;
    return bits;
}

int ctx_analyze(ctx_work *w, const uint8_t *x, size_t n, int level, uint64_t limit_bits,
                ctx_model *m)
{
    int cand[8], nc = 0, i, j, stride, tries, iters;
    double est[8], low[8];
    ctx_model trial;

    if (n < 256) return 0;
    cand[nc++] = 1;
    cand[nc++] = 2;
    cand[nc++] = 3;
    cand[nc++] = 4;
    stride = detect_stride(x, n);
    if (stride > 4) cand[nc++] = stride;
    if (level >= 2 && stride > 4 && 2 * stride <= CTX_MAX_DIST) cand[nc++] = 2 * stride;

    /* rank by entropy + 6 bits per (context, symbol) pair; low[] is an
     * optimistic bound (2 bits per pair) used to skip hopeless blocks */
    for (i = 0; i < nc; i++) {
        double nnz, h;
        build_hist(w->H, w->tot, x, n, cand[i]);
        h = cond_entropy(w, &nnz);
        est[i] = h + 6.0 * nnz;
        low[i] = h + 2.0 * nnz;
    }
    for (i = 1; i < nc; i++) { /* sort candidates by estimate */
        double e = est[i], lo = low[i];
        int c = cand[i];
        for (j = i - 1; j >= 0 && est[j] > e; j--) {
            est[j + 1] = est[j];
            low[j + 1] = low[j];
            cand[j + 1] = cand[j];
        }
        est[j + 1] = e;
        low[j + 1] = lo;
        cand[j + 1] = c;
    }
    {
        double best_low = low[0];
        for (i = 1; i < nc; i++)
            if (low[i] < best_low) best_low = low[i];
        if (best_low >= (double)limit_bits) return 0; /* cannot beat classic Huffman */
    }

    tries = level >= 2 ? 3 : (nc > 1 && est[1] < est[0] * 1.03 ? 2 : 1);
    iters = level >= 2 ? 12 : 4;
    m->bits = UINT64_MAX;
    m->k = 0;
    for (i = 0; i < tries && i < nc; i++) {
        cluster_distance(w, x, n, cand[i], iters, level >= 2 ? 128 : CTX_INIT_CLUSTERS, &trial);
        if (trial.k >= 2 && trial.bits < m->bits) *m = trial;
    }
    return m->k >= 2;
}

/* ------------------------------------------------------ report helpers -- */

static double xlog2x(double v)
{
    return v > 0 ? v * log2(v) : 0;
}

double entropy0_bits(const uint8_t *data, size_t n)
{
    uint64_t cnt[256];
    double bits;
    size_t i;
    memset(cnt, 0, sizeof cnt);
    for (i = 0; i < n; i++) cnt[data[i]]++;
    bits = xlog2x((double)n);
    for (i = 0; i < 256; i++) bits -= xlog2x((double)cnt[i]);
    return bits;
}

double entropy_ctx_bits(const uint8_t *data, size_t n, int dist)
{
    uint32_t (*H)[256] = (uint32_t(*)[256])xcalloc(256 * 256, sizeof(uint32_t));
    double bits = 0;
    size_t i;
    int c, s;
    for (i = 0; i < n; i++) H[i >= (size_t)dist ? data[i - (size_t)dist] : 0][data[i]]++;
    for (c = 0; c < 256; c++) {
        double t = 0;
        for (s = 0; s < 256; s++) t += H[c][s];
        bits += xlog2x(t);
        for (s = 0; s < 256; s++) bits -= xlog2x((double)H[c][s]);
    }
    free(H);
    return bits;
}
