/*
 * heal.c - Reed-Solomon recovery data: GF(256) arithmetic, encoding,
 * erasure rebuilding, single-error column correction, file section I/O.
 *
 * Recovery section layout (little-endian), appended after the L bytes of
 * compressed data:
 *     RHDR | CRC table | m parity stripes | CRC table copy | RHDR copy
 * RHDR (40 bytes): "PHXR", version, m, 0, 0, k (4), s (4), L (8),
 *                  CRC of the CRC table (4), 8 zero bytes, CRC of bytes 0..35.
 * The CRC table holds k data-stripe CRCs followed by m parity-stripe CRCs.
 * Header and table are stored twice so that one copy can be damaged.
 */
#include "heal.h"

#include <stdlib.h>
#include <string.h>

#include "crc32.h"
#include "util.h"

/* ============================ GF(2^8) ===================================== */

static uint8_t gexp[512], glog[256];
static uint8_t gmul[256][256];
static int     gf_ready = 0;

void gf_init(void)
{
    int i, a, b, x = 1;
    if (gf_ready) return;
    for (i = 0; i < 255; i++) {
        gexp[i] = (uint8_t)x;
        glog[x] = (uint8_t)i;
        x <<= 1;
        if (x & 0x100) x ^= 0x11D;
    }
    for (i = 255; i < 512; i++) gexp[i] = gexp[i - 255];
    for (a = 0; a < 256; a++)
        for (b = 0; b < 256; b++)
            gmul[a][b] = (a && b) ? gexp[glog[a] + glog[b]] : 0;
    gf_ready = 1;
}

uint8_t gf_mul(uint8_t a, uint8_t b)
{
    return gmul[a][b];
}

uint8_t gf_inv(uint8_t a)
{
    return gexp[255 - glog[a]];
}

/* C[j][i] = 1 / (X_j + Y_i) with X_j = j (j < 128) and Y_i = 255 - i
 * (i < 128). The two sets never overlap, so the sum is never 0. */
uint8_t rs_coef(uint32_t j, uint32_t i)
{
    return gf_inv((uint8_t)(j ^ (255u - i)));
}

void rs_accumulate(uint8_t *row, const uint8_t *stripe, size_t s, uint32_t j, uint32_t i)
{
    const uint8_t *mt = gmul[rs_coef(j, i)];
    size_t x;
    for (x = 0; x < s; x++) row[x] ^= mt[stripe[x]];
}

/* Gauss-Jordan inversion of an n x n matrix over GF(256). */
static int gf_invert(uint8_t *a, uint8_t *inv, int n)
{
    int r, c, col;
    memset(inv, 0, (size_t)(n * n));
    for (r = 0; r < n; r++) inv[r * n + r] = 1;
    for (col = 0; col < n; col++) {
        int piv = -1;
        uint8_t p;
        for (r = col; r < n; r++)
            if (a[r * n + col]) { piv = r; break; }
        if (piv < 0) return -1;
        if (piv != col)
            for (c = 0; c < n; c++) {
                uint8_t t = a[col * n + c]; a[col * n + c] = a[piv * n + c]; a[piv * n + c] = t;
                t = inv[col * n + c]; inv[col * n + c] = inv[piv * n + c]; inv[piv * n + c] = t;
            }
        p = gf_inv(a[col * n + col]);
        for (c = 0; c < n; c++) {
            a[col * n + c] = gmul[p][a[col * n + c]];
            inv[col * n + c] = gmul[p][inv[col * n + c]];
        }
        for (r = 0; r < n; r++) {
            uint8_t f = a[r * n + col];
            if (r == col || !f) continue;
            for (c = 0; c < n; c++) {
                a[r * n + c] ^= gmul[f][a[col * n + c]];
                inv[r * n + c] ^= gmul[f][inv[col * n + c]];
            }
        }
    }
    return 0;
}

int rs_rebuild(uint8_t *data, uint32_t k, size_t s, const int *bad, const uint8_t *const *prow,
               const int *pok, uint32_t m)
{
    uint32_t E[RS_MAX_K], R[RS_MAX_M], e = 0, p = 0, i, a, b;
    uint8_t M[RS_MAX_M * RS_MAX_M], Minv[RS_MAX_M * RS_MAX_M], *rhs;

    gf_init();
    for (i = 0; i < k; i++)
        if (bad[i]) E[e++] = i;
    if (e == 0) return 0;
    for (i = 0; i < m; i++)
        if (pok[i]) R[p++] = i;
    if (e > p) return -1;

    /* M[a][b] = C[R[a]][E[b]] - a square piece of a Cauchy matrix */
    for (a = 0; a < e; a++)
        for (b = 0; b < e; b++) M[a * e + b] = rs_coef(R[a], E[b]);
    if (gf_invert(M, Minv, (int)e)) return -1;

    /* right-hand side: parity minus what the healthy stripes contribute */
    rhs = (uint8_t *)xmalloc(e * s);
    for (a = 0; a < e; a++) {
        uint8_t *row = rhs + (size_t)a * s;
        memcpy(row, prow[R[a]], s);
        for (i = 0; i < k; i++)
            if (!bad[i]) rs_accumulate(row, data + (size_t)i * s, s, R[a], i);
    }
    /* lost stripes = M^-1 * rhs */
    for (b = 0; b < e; b++) {
        uint8_t *dst = data + (size_t)E[b] * s;
        memset(dst, 0, s);
        for (a = 0; a < e; a++) {
            const uint8_t *mt = gmul[Minv[b * e + a]], *src = rhs + (size_t)a * s;
            size_t x;
            if (!Minv[b * e + a]) continue;
            for (x = 0; x < s; x++) dst[x] ^= mt[src[x]];
        }
    }
    free(rhs);
    return 0;
}

uint64_t rs_fix_columns(uint8_t *data, uint32_t k, size_t s, const int *bad,
                        const uint8_t *const *prow, const int *pok, uint32_t m)
{
    uint32_t G[RS_MAX_M], g = 0, i, j;
    int16_t where[256];
    uint8_t *syn, c1[RS_MAX_K];
    uint64_t fixed = 0;
    size_t x;

    gf_init();
    for (j = 0; j < m; j++)
        if (pok[j]) G[g++] = j;
    if (g < 2) return 0;

    /* syndromes: S_g[x] = P_g[x] + sum_i C[g][i] * D_i[x]  (0 if column ok) */
    syn = (uint8_t *)xmalloc((size_t)g * s);
    for (j = 0; j < g; j++) {
        memcpy(syn + (size_t)j * s, prow[G[j]], s);
        for (i = 0; i < k; i++) rs_accumulate(syn + (size_t)j * s, data + (size_t)i * s, s, G[j], i);
    }
    /* With one error e at stripe z: S_g = C[g][z] * e, so S_1 / S_0 equals
     * C[G1][z] / C[G0][z], which is different for every z (a Moebius map). */
    for (i = 0; i < 256; i++) where[i] = -1;
    for (i = 0; i < k; i++) {
        c1[i] = rs_coef(G[0], i);
        where[gmul[rs_coef(G[1], i)][gf_inv(c1[i])]] = (int16_t)i;
    }
    for (x = 0; x < s; x++) {
        uint8_t s0 = syn[x], e;
        int z, ok = 1;
        if (!s0) continue;
        for (j = 1; j < g; j++)
            if (!syn[(size_t)j * s + x]) { ok = 0; break; }
        if (!ok) continue;
        z = where[gmul[syn[s + x]][gf_inv(s0)]];
        if (z < 0 || !bad[z]) continue;
        e = gmul[s0][gf_inv(c1[z])];
        for (j = 2; j < g && ok; j++)
            if (syn[(size_t)j * s + x] != gmul[rs_coef(G[j], (uint32_t)z)][e]) ok = 0;
        if (!ok) continue;
        data[(size_t)z * s + x] ^= e;
        fixed++;
    }
    free(syn);
    return fixed;
}

/* ============================ section I/O ================================= */

int heal_plan(uint64_t L, int percent, uint32_t *k, uint32_t *m, uint32_t *s)
{
    uint64_t kk, ss, mm;
    if (percent <= 0 || L == 0) return 0;
    kk = (L + 511) / 512;                 /* aim for stripes of >= 512 bytes */
    if (kk > RS_MAX_K) kk = RS_MAX_K;
    if (kk < 1) kk = 1;
    ss = (L + kk - 1) / kk;
    kk = (L + ss - 1) / ss;               /* every stripe non-empty */
    mm = ((uint64_t)percent * kk + 50) / 100;
    if (mm < 1) mm = 1;
    if (mm > RS_MAX_M) mm = RS_MAX_M;
    if (ss > 0xFFFFFFFFu) return 0;
    *k = (uint32_t)kk;
    *m = (uint32_t)mm;
    *s = (uint32_t)ss;
    return 1;
}

static void make_rhdr(uint8_t *h, uint32_t k, uint32_t m, uint32_t s, uint64_t L, uint32_t tcrc)
{
    memset(h, 0, RHDR_SIZE);
    memcpy(h, "PHXR", 4);
    h[4] = 1;
    h[5] = (uint8_t)m;
    put32(h + 8, k);
    put32(h + 12, s);
    put64(h + 16, L);
    put32(h + 24, tcrc);
    put32(h + 36, crc32_update(0, h, 36));
}

static uint64_t section_size(uint32_t k, uint32_t m, uint32_t s)
{
    return 2 * (uint64_t)RHDR_SIZE + 8 * (uint64_t)(k + m) + (uint64_t)m * s;
}

int heal_append(FILE *f, uint64_t L, uint32_t k, uint32_t m, uint32_t s, uint64_t *written)
{
    uint8_t *stripe, *par, *table, rh[RHDR_SIZE];
    uint32_t i, j, tcrc;
    int rc = -1;

    gf_init();
    stripe = (uint8_t *)xmalloc(s);
    par = (uint8_t *)xcalloc(m, s);
    table = (uint8_t *)xmalloc(4 * (size_t)(k + m));
    fflush(f);
    if (phx_seek(f, 0)) goto done;
    for (i = 0; i < k; i++) {
        uint64_t off = (uint64_t)i * s;
        size_t len = (size_t)(L - off < s ? L - off : s);
        if (phx_read_exact(f, stripe, len)) goto done;
        memset(stripe + len, 0, s - len);
        put32(table + 4 * i, crc32_update(0, stripe, len));
        for (j = 0; j < m; j++) rs_accumulate(par + (size_t)j * s, stripe, s, j, i);
    }
    for (j = 0; j < m; j++) put32(table + 4 * (k + j), crc32_update(0, par + (size_t)j * s, s));
    tcrc = crc32_update(0, table, 4 * (size_t)(k + m));
    make_rhdr(rh, k, m, s, L, tcrc);
    if (phx_seek(f, (int64_t)L)) goto done;
    if (phx_write_exact(f, rh, RHDR_SIZE) || phx_write_exact(f, table, 4 * (size_t)(k + m)) ||
        phx_write_exact(f, par, (size_t)m * s) ||
        phx_write_exact(f, table, 4 * (size_t)(k + m)) || phx_write_exact(f, rh, RHDR_SIZE))
        goto done;
    if (written) *written = section_size(k, m, s);
    rc = 0;
done:
    free(stripe);
    free(par);
    free(table);
    return rc;
}

/* Validates an RHDR found at file offset `at`. */
static int parse_rhdr(const uint8_t *h, int64_t at, int64_t fsize, heal_info *hi, uint32_t *tcrc)
{
    uint32_t k, m, s;
    uint64_t L;
    if (memcmp(h, "PHXR", 4) || h[4] != 1) return -1;
    if (get32(h + 36) != crc32_update(0, h, 36)) return -1;
    m = h[5];
    k = get32(h + 8);
    s = get32(h + 12);
    L = get64(h + 16);
    if (k < 1 || k > RS_MAX_K || m < 1 || m > RS_MAX_M || s < 1 || L < 1) return -1;
    if ((L + s - 1) / s != k) return -1;
    if ((uint64_t)fsize != L + section_size(k, m, s)) return -1;
    if (at != (int64_t)L && at != fsize - RHDR_SIZE) return -1;
    hi->k = k;
    hi->m = m;
    hi->s = s;
    hi->L = L;
    *tcrc = get32(h + 24);
    return 0;
}

static int read_at(FILE *f, int64_t off, void *buf, size_t n)
{
    if (off < 0 || phx_seek(f, off)) return -1;
    return phx_read_exact(f, buf, n);
}

int heal_locate(FILE *f, int64_t fsize, heal_info *hi)
{
    uint8_t h[RHDR_SIZE];
    uint32_t tcrc = 0;
    int found = 0, copy;
    memset(hi, 0, sizeof *hi);
    if (fsize < 2 * RHDR_SIZE) return -1;

    /* 1) the copy at the very end */
    if (!read_at(f, fsize - RHDR_SIZE, h, RHDR_SIZE) && !parse_rhdr(h, fsize - RHDR_SIZE, fsize, hi, &tcrc))
        found = 1;
    /* 2) otherwise search backwards for the first copy */
    if (!found) {
        enum { CH = 65536 };
        uint8_t *buf = (uint8_t *)xmalloc(CH + RHDR_SIZE);
        int64_t end = fsize - RHDR_SIZE;
        while (end > 0 && !found) {
            int64_t start = end > CH ? end - CH : 0;
            size_t n = (size_t)(end - start) + RHDR_SIZE, i;
            if (start + (int64_t)n > fsize) n = (size_t)(fsize - start);
            if (read_at(f, start, buf, n)) break;
            for (i = n >= RHDR_SIZE ? n - RHDR_SIZE + 1 : 0; i-- > 0;)
                if (buf[i] == 'P' && !memcmp(buf + i, "PHXR", 4) &&
                    !parse_rhdr(buf + i, start + (int64_t)i, fsize, hi, &tcrc)) {
                    found = 1;
                    break;
                }
            end = start;
        }
        free(buf);
    }
    if (!found) return -1;

    /* stripe CRC table: try the copy at the end, then the first copy */
    {
        size_t tb = 4 * (size_t)(hi->k + hi->m);
        uint8_t *table = (uint8_t *)xmalloc(tb);
        int64_t offs[2];
        offs[0] = fsize - RHDR_SIZE - (int64_t)tb;
        offs[1] = (int64_t)hi->L + RHDR_SIZE;
        for (copy = 0; copy < 2; copy++)
            if (!read_at(f, offs[copy], table, tb) && crc32_update(0, table, tb) == tcrc) {
                uint32_t i;
                hi->crc = (uint32_t *)xmalloc(tb);
                for (i = 0; i < hi->k + hi->m; i++) hi->crc[i] = get32(table + 4 * i);
                break;
            }
        free(table);
    }
    hi->parity_off = (int64_t)hi->L + RHDR_SIZE + 4 * (int64_t)(hi->k + hi->m);
    return 0;
}

void heal_info_free(heal_info *hi)
{
    free(hi->crc);
    hi->crc = NULL;
}

static size_t stripe_len(const heal_info *hi, uint32_t i)
{
    uint64_t off = (uint64_t)i * hi->s;
    return (size_t)(hi->L - off < hi->s ? hi->L - off : hi->s);
}

static uint32_t count_bad(const heal_info *hi, const uint8_t *data, int *bad)
{
    uint32_t i, n = 0;
    for (i = 0; i < hi->k; i++) {
        bad[i] = crc32_update(0, data + (size_t)i * hi->s, stripe_len(hi, i)) != hi->crc[i];
        n += (uint32_t)bad[i];
    }
    return n;
}

int heal_repair(uint8_t *buf, uint64_t L, const heal_info *hi, FILE *f, heal_report *rep)
{
    uint32_t k = hi->k, m = hi->m, i, j, nbad, good_par = 0, still;
    size_t s = hi->s;
    uint8_t *data, *par;
    const uint8_t *prow[RS_MAX_M];
    int bad[RS_MAX_K], bad0[RS_MAX_K], pok[RS_MAX_M];

    memset(rep, 0, sizeof *rep);
    if (!hi->crc || L != hi->L) return -1;
    gf_init();

    data = (uint8_t *)xcalloc(k, s);
    memcpy(data, buf, (size_t)L);
    par = (uint8_t *)xcalloc(m, s);
    if (phx_seek(f, hi->parity_off) == 0) {
        size_t got = fread(par, 1, (size_t)m * s, f); /* a short read just fails the CRCs */
        (void)got;
    }
    for (j = 0; j < m; j++) {
        prow[j] = par + (size_t)j * s;
        pok[j] = crc32_update(0, prow[j], s) == hi->crc[k + j];
        good_par += (uint32_t)pok[j];
        rep->parity_bad += (uint32_t)!pok[j];
    }

    nbad = count_bad(hi, data, bad);
    rep->stripes_bad = nbad;
    memcpy(bad0, bad, sizeof bad);
    if (nbad == 0) goto out;

    if (nbad > good_par) { /* scattered damage: try per-column correction first */
        rep->bytes_fixed = rs_fix_columns(data, k, s, bad, prow, pok, m);
        nbad = count_bad(hi, data, bad);
    }
    if (nbad > 0 && nbad <= good_par) {
        rs_rebuild(data, k, s, bad, prow, pok, m);
        nbad = count_bad(hi, data, bad);
    }
    /* copy back only stripes that are verified good now */
    for (i = 0; i < k; i++)
        if (bad0[i] && !bad[i])
            memcpy(buf + (size_t)i * s, data + (size_t)i * s, stripe_len(hi, i));
out:
    still = nbad;
    rep->stripes_fixed = rep->stripes_bad - still;
    free(data);
    free(par);
    return still ? 1 : 0;
}
