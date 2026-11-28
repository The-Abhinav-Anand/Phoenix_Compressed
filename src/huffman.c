/*
 * huffman.c - Huffman tree, length limiting, canonical codes, decode tables.
 */
#include "huffman.h"

#include <stdlib.h>
#include <string.h>

#include "util.h"

/* ===================== min-heap (priority queue) ========================
 * Keys are (weight, id). Using the id as a tie-breaker makes the result
 * deterministic: among equal weights, the node created first wins. */

typedef struct {
    int            *a;
    int             n;
    const uint64_t *w;
} heap;

static int lighter(const heap *h, int x, int y)
{
    return h->w[x] < h->w[y] || (h->w[x] == h->w[y] && x < y);
}

static void heap_push(heap *h, int id)
{
    int i = h->n++;
    h->a[i] = id;
    while (i > 0) {
        int p = (i - 1) / 2, tmp;
        if (!lighter(h, h->a[i], h->a[p])) break;
        tmp = h->a[i]; h->a[i] = h->a[p]; h->a[p] = tmp;
        i = p;
    }
}

static int heap_pop(heap *h)
{
    int top = h->a[0], i = 0;
    h->a[0] = h->a[--h->n];
    for (;;) {
        int l = 2 * i + 1, r = l + 1, m = i, tmp;
        if (l < h->n && lighter(h, h->a[l], h->a[m])) m = l;
        if (r < h->n && lighter(h, h->a[r], h->a[m])) m = r;
        if (m == i) break;
        tmp = h->a[i]; h->a[i] = h->a[m]; h->a[m] = tmp;
        i = m;
    }
    return top;
}

/* ===================== 1. the textbook tree ============================== */

void huf_tree_build(const uint64_t *weights, int n, huf_tree *t)
{
    int total = n > 0 ? 2 * n - 1 : 1, i, next = n;
    heap h;

    t->n = n;
    t->count = n > 0 ? total : 0;
    t->w = (uint64_t *)xmalloc(sizeof(uint64_t) * (size_t)total);
    t->left = (int *)xmalloc(sizeof(int) * (size_t)total);
    t->right = (int *)xmalloc(sizeof(int) * (size_t)total);
    t->root = -1;
    if (n <= 0) return;

    for (i = 0; i < total; i++) {
        t->w[i] = i < n ? weights[i] : 0;
        t->left[i] = t->right[i] = -1;
    }
    h.a = (int *)xmalloc(sizeof(int) * (size_t)n);
    h.n = 0;
    h.w = t->w;
    for (i = 0; i < n; i++) heap_push(&h, i);

    /* Greedy step: join the two lightest nodes until one tree remains. */
    while (h.n > 1) {
        int a = heap_pop(&h); /* lighter -> left child (bit 0)  */
        int b = heap_pop(&h); /* heavier -> right child (bit 1) */
        t->w[next] = t->w[a] + t->w[b];
        t->left[next] = a;
        t->right[next] = b;
        heap_push(&h, next);
        next++;
    }
    t->root = heap_pop(&h);
    free(h.a);
}

void huf_tree_free(huf_tree *t)
{
    free(t->w);
    free(t->left);
    free(t->right);
    t->w = NULL;
    t->left = t->right = NULL;
}

void huf_tree_depths(const huf_tree *t, int *depth)
{
    int i;
    if (t->root < 0) return;
    depth[t->root] = 0;
    /* A parent always has a larger id than its children, so walking the ids
     * downwards visits every parent before its children. */
    for (i = t->root; i >= t->n; i--) {
        depth[t->left[i]] = depth[i] + 1;
        depth[t->right[i]] = depth[i] + 1;
    }
}

/* ===================== 2. length-limited code lengths ==================== */

void huf_build_lengths(const uint32_t counts[256], uint8_t len[256])
{
    uint64_t w[256];
    int sym[256], order[256], depth[511], bl[257];
    int n = 0, i, j, k, L, maxd = 0;
    huf_tree t;

    memset(len, 0, 256);
    for (i = 0; i < 256; i++)
        if (counts[i]) {
            sym[n] = i;
            w[n] = counts[i];
            n++;
        }
    if (n == 0) return;
    if (n == 1) { /* one symbol still needs a 1-bit code */
        len[sym[0]] = 1;
        return;
    }

    huf_tree_build(w, n, &t);
    huf_tree_depths(&t, depth);
    memset(bl, 0, sizeof bl);
    for (i = 0; i < n; i++) {
        bl[depth[i]]++;
        if (depth[i] > maxd) maxd = depth[i];
    }
    huf_tree_free(&t);

    /*
     * Length limiting (the method from the JPEG standard, Annex K.3).
     * While some leaves are deeper than HUF_MAXBITS: take two sibling leaves
     * from the deepest level i, lift one to level i-1 (replacing their parent)
     * and hang the other one, together with a leaf from a shallower level j,
     * one level below j. The Kraft sum stays exactly 1, so the code remains a
     * valid, complete prefix code - only slightly longer on average.
     */
    for (i = maxd; i > HUF_MAXBITS; i--) {
        while (bl[i] > 0) {
            j = i - 2;
            while (j > 1 && bl[j] == 0) j--;
            bl[i] -= 2;
            bl[i - 1] += 1;
            bl[j + 1] += 2;
            bl[j] -= 1;
        }
    }

    /* Most frequent symbol gets the shortest length (ties: smaller byte). */
    for (i = 0; i < n; i++) order[i] = i;
    for (i = 1; i < n; i++) { /* insertion sort, n <= 256 */
        int x = order[i];
        j = i - 1;
        while (j >= 0 && (w[order[j]] < w[x] || (w[order[j]] == w[x] && sym[order[j]] > sym[x]))) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = x;
    }
    k = 0;
    for (L = 1; L <= HUF_MAXBITS; L++)
        for (j = 0; j < bl[L]; j++) len[sym[order[k++]]] = (uint8_t)L;
}

/* ===================== 3. canonical codes ================================ */

static void canonical(const uint8_t len[256], uint16_t code[256])
{
    int bl[HUF_MAXBITS + 1], b, s;
    uint32_t next[HUF_MAXBITS + 1], c = 0;
    memset(bl, 0, sizeof bl);
    for (s = 0; s < 256; s++)
        if (len[s]) bl[len[s]]++;
    bl[0] = 0;
    next[0] = 0;
    for (b = 1; b <= HUF_MAXBITS; b++) {
        c = (c + (uint32_t)bl[b - 1]) << 1;
        next[b] = c;
    }
    for (s = 0; s < 256; s++) code[s] = len[s] ? (uint16_t)next[len[s]]++ : 0;
}

void huf_assign_codes(huf_code *c)
{
    canonical(c->len, c->code);
}

/* ===================== 4. decode table =================================== */

int huf_build_dtable(const uint8_t len[256], huf_dtable *t)
{
    uint16_t code[256];
    uint32_t kraft = 0;
    int s, used = 0;

    for (s = 0; s < 256; s++) {
        if (!len[s]) continue;
        if (len[s] > HUF_MAXBITS) return -1;
        kraft += 1u << (HUF_MAXBITS - len[s]);
        used++;
    }
    /* Must be a complete prefix code; the only exception is the lone
     * 1-bit code used when a block contains a single distinct byte. */
    if (used == 0 || kraft > HUF_TSIZE) return -1;
    if (kraft < HUF_TSIZE && !(used == 1 && kraft == HUF_TSIZE / 2)) return -1;

    memset(t->e, 0, sizeof t->e);
    canonical(len, code);
    for (s = 0; s < 256; s++) {
        uint32_t start, cnt, i;
        if (!len[s]) continue;
        start = (uint32_t)code[s] << (HUF_MAXBITS - len[s]);
        cnt = 1u << (HUF_MAXBITS - len[s]);
        for (i = 0; i < cnt; i++) t->e[start + i] = (uint16_t)((len[s] << 8) | s);
    }
    return 0;
}

uint64_t huf_data_bits(const uint32_t counts[256], const uint8_t len[256])
{
    uint64_t bits = 0;
    int s;
    for (s = 0; s < 256; s++) bits += (uint64_t)counts[s] * len[s];
    return bits;
}

/* ===================== code-length table storage ========================= */

uint32_t huf_table_bits(const uint8_t len[256])
{
    uint32_t bits = 8;
    int s, prev = -1;
    for (s = 0; s < 256; s++)
        if (len[s]) {
            bits += gamma_bits((uint32_t)(s - prev)) + 4;
            prev = s;
        }
    return bits;
}

void huf_write_table(bitwriter *w, const uint8_t len[256])
{
    int s, prev = -1, used = 0;
    for (s = 0; s < 256; s++) used += len[s] != 0;
    bw_put(w, (uint32_t)(used - 1), 8);
    for (s = 0; s < 256; s++)
        if (len[s]) {
            bw_put_gamma(w, (uint32_t)(s - prev)); /* gap to previous symbol, >= 1 */
            bw_put(w, (uint32_t)(len[s] - 1), 4);
            prev = s;
        }
}

int huf_read_table(bitreader *r, uint8_t len[256])
{
    int used, k, prev = -1;
    memset(len, 0, 256);
    used = (int)br_get(r, 8) + 1;
    for (k = 0; k < used; k++) {
        uint32_t gap = br_get_gamma(r, 8);
        int s, L;
        if (gap == 0) return -1;
        s = prev + (int)gap;
        if (s > 255) return -1;
        L = (int)br_get(r, 4) + 1;
        if (L > HUF_MAXBITS) return -1;
        len[s] = (uint8_t)L;
        prev = s;
    }
    return 0;
}
