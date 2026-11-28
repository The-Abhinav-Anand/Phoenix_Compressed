/*
 * container.c - reading and writing .phx files, including the repair path.
 *
 * Decompression has two paths:
 *   fast path   : stream through the file, checking every CRC. Used when the
 *                 file is healthy (the normal case). Constant memory.
 *   repair path : taken as soon as anything looks wrong. Loads the data into
 *                 memory, applies Reed-Solomon repair (if recovery data
 *                 exists), then parses block by block, fixing single flipped
 *                 bits with CRC syndromes, re-synchronising after destroyed
 *                 headers and zero-filling whatever cannot be saved, so the
 *                 rest of the file still comes back at the right offsets.
 */
#include "container.h"

#include <stdlib.h>
#include <string.h>

#include "block.h"
#include "crc32.h"
#include "heal.h"
#include "util.h"

static const uint8_t SIG[PHX_SIG_LEN] = { 0x89, 'P', 'H', 'X', '\r', '\n', 0x1A, '\n' };
static const uint8_t SYNC[4] = { 0xB7, 'P', 'H', 'B' };

/* =========================== headers ===================================== */

typedef struct {
    int      type;
    uint32_t index, raw_len, plen, raw_crc, pcrc;
} bhdr;

typedef struct {
    int    level, log2;
    size_t len;              /* header size in bytes */
    char   name[256];
} fhdr;

static void make_bhdr(uint8_t *h, const bhdr *b)
{
    memcpy(h, SYNC, 4);
    h[4] = (uint8_t)b->type;
    h[5] = 0;
    put32(h + 6, b->index);
    put32(h + 10, b->raw_len);
    put32(h + 14, b->plen);
    put32(h + 18, b->raw_crc);
    put32(h + 22, b->pcrc);
    put32(h + 26, crc32_update(0, h, 26));
}

static int read_bhdr(const uint8_t *h, bhdr *b)
{
    if (memcmp(h, SYNC, 4) || get32(h + 26) != crc32_update(0, h, 26)) return -1;
    b->type = h[4];
    b->index = get32(h + 6);
    b->raw_len = get32(h + 10);
    b->plen = get32(h + 14);
    b->raw_crc = get32(h + 18);
    b->pcrc = get32(h + 22);
    return (b->type <= BT_CTX && h[5] == 0) ? 0 : -1;
}

/* Plausibility checks on top of the CRC. B = block size (0 if unknown). */
static int bhdr_sane(const bhdr *b, uint32_t B)
{
    uint32_t maxb = B ? B : (1u << PHX_MAX_BLOCK_LOG2);
    if (b->type == BT_END) return b->pcrc == 0;
    if (b->raw_len < 1 || b->raw_len > maxb) return 0;
    if (b->plen < 1 || b->plen > b->raw_len) return 0;
    if (b->type == BT_STORED && b->plen != b->raw_len) return 0;
    if (b->type == BT_RLE && b->plen != 1) return 0;
    return 1;
}

static size_t make_fhdr(uint8_t *h, int level, int log2, const char *name)
{
    size_t nl = strlen(name);
    if (nl > 255) nl = 255;
    memcpy(h, SIG, PHX_SIG_LEN);
    h[8] = 1; /* format version */
    h[9] = (uint8_t)level;
    h[10] = (uint8_t)log2;
    h[11] = (uint8_t)nl;
    memcpy(h + 12, name, nl);
    put32(h + 12 + nl, crc32_update(0, h, 12 + nl));
    return 16 + nl;
}

static int read_fhdr(const uint8_t *h, uint64_t avail, fhdr *fh)
{
    size_t nl;
    if (avail < 16 || memcmp(h, SIG, PHX_SIG_LEN) || h[8] != 1) return -1;
    nl = h[11];
    if (avail < 16 + nl) return -1;
    if (get32(h + 12 + nl) != crc32_update(0, h, 12 + nl)) return -1;
    if (h[9] > LEVEL_MAX || h[10] < PHX_MIN_BLOCK_LOG2 || h[10] > PHX_MAX_BLOCK_LOG2) return -1;
    fh->level = h[9];
    fh->log2 = h[10];
    fh->len = 16 + nl;
    memcpy(fh->name, h + 12, nl);
    fh->name[nl] = 0;
    return 0;
}

/* =========================== output sink ================================= */

typedef struct {
    FILE    *f;        /* NULL = only count (test mode) */
    uint64_t n;
    uint32_t crc;
    int      err;
} sink;

static void sink_init(sink *s, FILE *f)
{
    s->f = f;
    s->n = 0;
    s->crc = 0;
    s->err = 0;
}

static void sink_put(sink *s, const uint8_t *p, size_t n)
{
    s->crc = crc32_update(s->crc, p, n);
    s->n += n;
    if (s->f && n && fwrite(p, 1, n, s->f) != n) s->err = 1;
}

static void sink_zero(sink *s, uint64_t n)
{
    static const uint8_t z[4096];
    while (n) {
        size_t c = n > sizeof z ? sizeof z : (size_t)n;
        sink_put(s, z, c);
        n -= c;
    }
}

/* =========================== small helpers =============================== */

static char *tmp_name(const char *path)
{
    size_t n = strlen(path);
    char *t = (char *)xmalloc(n + 6);
    memcpy(t, path, n);
    memcpy(t + n, ".part", 6);
    return t;
}

static void progress(const char *what, uint64_t done, uint64_t total, double t0, double *last)
{
    double now = phx_now(), el = now - t0;
    char sp[32];
    int i, bar = 30, fill;
    if (!total || now - *last < 0.1) return;
    *last = now;
    fill = (int)((double)done / (double)total * bar);
    fprintf(stderr, "\r  %s [", what);
    for (i = 0; i < bar; i++) fputc(i < fill ? '#' : '.', stderr);
    fprintf(stderr, "] %3d%%  %s/s   ", (int)(100.0 * (double)done / (double)total),
            fmt_bytes(sp, el > 0 ? (uint64_t)((double)done / el) : 0));
    fflush(stderr);
}

static void progress_clear(int shown)
{
    if (shown) fprintf(stderr, "\r%70s\r", "");
}

static void note_lost(phx_report *r, uint64_t off, uint64_t len)
{
    if (!len) return;
    r->bytes_lost += len;
    r->damaged = 1;
    if (r->nlost > 0 && r->lost_off[r->nlost - 1] + r->lost_len[r->nlost - 1] == off) {
        r->lost_len[r->nlost - 1] += len; /* merge neighbouring ranges */
        return;
    }
    if (r->nlost < PHX_MAX_LOST) {
        r->lost_off[r->nlost] = off;
        r->lost_len[r->nlost] = len;
        r->nlost++;
    }
}

/* =========================== compression ================================= */

int phx_compress(const char *in_path, const char *out_path, const phx_opts *o, phx_report *r)
{
    FILE *in, *out;
    char *tmp;
    uint8_t *ibuf, *pbuf, head[300], bh[PHX_BLK_HDR];
    block_enc *enc;
    uint32_t B = 1u << o->block_log2, index = 0, crc_all = 0, k, m, s;
    uint64_t total = 0, L;
    int64_t in_size;
    double t0 = phx_now(), last = 0;
    int show, ok = 1;
    bhdr b;

    memset(r, 0, sizeof *r);
    in = phx_fopen(in_path, "rb");
    if (!in) {
        phx_error("cannot open '%s'", in_path);
        return PHX_EUSAGE;
    }
    in_size = phx_fsize(in);
    tmp = tmp_name(out_path);
    out = phx_fopen(tmp, "w+b");
    if (!out) {
        phx_error("cannot create '%s'", tmp);
        fclose(in);
        free(tmp);
        return PHX_EUSAGE;
    }
    L = make_fhdr(head, o->level, o->block_log2, phx_basename(in_path));
    ok = !phx_write_exact(out, head, (size_t)L);

    enc = benc_new(B, o->level);
    ibuf = (uint8_t *)xmalloc(B);
    pbuf = (uint8_t *)xmalloc(B);
    show = o->progress && in_size > (1 << 20) && phx_stderr_is_tty();

    while (ok) {
        size_t n = fread(ibuf, 1, B, in), plen;
        block_info bi;
        if (n == 0) break;
        plen = benc_encode(enc, ibuf, n, pbuf, &bi);
        b.type = bi.type;
        b.index = index;
        b.raw_len = (uint32_t)n;
        b.plen = (uint32_t)plen;
        b.raw_crc = crc32_update(0, ibuf, n);
        b.pcrc = crc32_update(0, pbuf, plen);
        make_bhdr(bh, &b);
        if (phx_write_exact(out, bh, PHX_BLK_HDR) || phx_write_exact(out, pbuf, plen)) ok = 0;
        L += PHX_BLK_HDR + plen;
        crc_all = crc32_update(crc_all, ibuf, n);
        total += n;
        index++;
        r->by_type[bi.type]++;
        /* what classic mode (one Huffman table per block) would have written */
        r->classic_size += PHX_BLK_HDR + (bi.type == BT_RLE ? 1
                           : ((bi.huff_bits + 7) / 8 < n ? (bi.huff_bits + 7) / 8 : n));
        if (bi.type == BT_CTX) r->ctx_dist_count[bi.ctx_dist]++;
        if (show) progress("compressing  ", total, (uint64_t)in_size, t0, &last);
    }
    progress_clear(show);
    if (ferror(in)) {
        phx_error("read error on '%s'", in_path);
        ok = 0;
    }

    /* END record: total size split in two 32-bit fields + CRC of everything */
    b.type = BT_END;
    b.index = index;
    b.raw_len = (uint32_t)total;
    b.plen = (uint32_t)(total >> 32);
    b.raw_crc = crc_all;
    b.pcrc = 0;
    make_bhdr(bh, &b);
    if (ok && phx_write_exact(out, bh, PHX_BLK_HDR)) ok = 0;
    L += PHX_BLK_HDR;

    r->recovery_size = 0;
    if (ok && o->recovery > 0 && L >= (uint64_t)o->recovery_min &&
        heal_plan(L, o->recovery, &k, &m, &s)) {
        if (heal_append(out, L, k, m, s, &r->recovery_size)) ok = 0;
        r->heal_k = k;
        r->heal_m = m;
        r->heal_s = s;
    }
    if (fflush(out) || ferror(out)) ok = 0;
    if (fclose(out)) ok = 0;
    fclose(in);
    if (!ok) {
        phx_error("could not write '%s' (disk full?)", out_path);
        remove(tmp);
    } else if (phx_replace_file(tmp, out_path)) {
        phx_error("could not rename '%s' to '%s'", tmp, out_path);
        remove(tmp);
        ok = 0;
    }

    r->classic_size += make_fhdr(head, o->level, o->block_log2, phx_basename(in_path)) + PHX_BLK_HDR;
    r->original = total;
    r->data_size = L;
    r->file_size = L + r->recovery_size;
    r->blocks = index;
    r->level = o->level;
    r->block_log2 = o->block_log2;
    r->seconds = phx_now() - t0;
    r->verified = ok;
    free(tmp);
    free(ibuf);
    free(pbuf);
    benc_free(enc);
    return ok ? PHX_OK : PHX_EUSAGE;
}

/* =========================== fast path =================================== */

/* 0 = perfect, 1 = something is wrong (use the repair path), -1 = write error */
static int fast_decode(FILE *f, uint64_t limit, sink *out, phx_report *r, int show, double t0)
{
    uint8_t h[300], bh[PHX_BLK_HDR], *pl = NULL, *ob = NULL;
    fhdr fh;
    bhdr b;
    uint64_t pos;
    uint32_t B, expect = 0;
    block_dec *dec = NULL;
    double last = 0;
    int rc = 1;
    size_t nl;

    if (phx_seek(f, 0) || fread(h, 1, 12, f) != 12 || memcmp(h, SIG, PHX_SIG_LEN)) return 1;
    nl = h[11];
    if (fread(h + 12, 1, nl + 4, f) != nl + 4 || read_fhdr(h, 16 + nl, &fh)) return 1;
    memcpy(r->name, fh.name, sizeof fh.name);
    r->level = fh.level;
    r->block_log2 = fh.log2;
    pos = fh.len;
    B = 1u << fh.log2;
    pl = (uint8_t *)xmalloc(B);
    ob = (uint8_t *)xmalloc(B);
    dec = bdec_new();

    for (;;) {
        if (pos + PHX_BLK_HDR > limit || fread(bh, 1, PHX_BLK_HDR, f) != PHX_BLK_HDR) break;
        if (read_bhdr(bh, &b) || !bhdr_sane(&b, B)) break;
        pos += PHX_BLK_HDR;
        if (b.type == BT_END) {
            uint64_t total = b.raw_len | ((uint64_t)b.plen << 32);
            if (b.index == expect && total == out->n && b.raw_crc == out->crc && pos == limit) rc = 0;
            break;
        }
        if (b.index != expect || pos + b.plen > limit) break;
        if (fread(pl, 1, b.plen, f) != b.plen) break;
        pos += b.plen;
        if (crc32_update(0, pl, b.plen) != b.pcrc) break;
        if (bdec_decode(dec, b.type, pl, b.plen, ob, b.raw_len)) break;
        if (crc32_update(0, ob, b.raw_len) != b.raw_crc) break;
        sink_put(out, ob, b.raw_len);
        if (out->err) { rc = -1; break; }
        r->blocks++;
        r->by_type[b.type]++;
        expect++;
        if (show) progress("decompressing", pos, limit, t0, &last);
    }
    progress_clear(show);
    r->original = out->n;
    free(pl);
    free(ob);
    bdec_free(dec);
    return rc;
}

/* =========================== repair path ================================= */

/* Reads a block header at p, repairing one flipped bit if possible. */
static int header_at(uint8_t *buf, uint64_t L, uint64_t p, uint32_t B, bhdr *b, phx_report *r)
{
    uint8_t *h = buf + p, save[4];
    int64_t loc;
    if (p + PHX_BLK_HDR > L) return -1;
#define GOOD() (!read_bhdr(h, b) && bhdr_sane(b, B) && (b->type == BT_END || p + PHX_BLK_HDR + b->plen <= L))
    if (GOOD()) return 0;
    loc = crc32_locate_bit(h, 26, get32(h + 26));
    if (loc >= 0) {
        h[loc >> 3] ^= (uint8_t)(1u << (loc & 7));
        if (GOOD()) { r->bits_fixed++; r->damaged = 1; return 0; }
        h[loc >> 3] ^= (uint8_t)(1u << (loc & 7));
    } else if (loc == CRC_LOCATE_IN_CRC) {
        memcpy(save, h + 26, 4);
        put32(h + 26, crc32_update(0, h, 26));
        if (GOOD()) { r->bits_fixed++; r->damaged = 1; return 0; }
        memcpy(h + 26, save, 4);
    }
#undef GOOD
    return -1;
}

/* Next offset >= from holding an intact block header, or -1. */
static int64_t find_header(const uint8_t *buf, uint64_t L, uint64_t from, uint32_t B)
{
    uint64_t p = from;
    bhdr b;
    while (p + PHX_BLK_HDR <= L) {
        const uint8_t *q = (const uint8_t *)memchr(buf + p, SYNC[0], (size_t)(L - PHX_BLK_HDR + 1 - p));
        if (!q) return -1;
        p = (uint64_t)(q - buf);
        if (!read_bhdr(q, &b) && bhdr_sane(&b, B) &&
            (b.type == BT_END || p + PHX_BLK_HDR + b.plen <= L))
            return (int64_t)p;
        p++;
    }
    return -1;
}

/* File header with single-bit repair (the bit may also be in the length byte). */
static int fix_fhdr(uint8_t *buf, uint64_t L, fhdr *fh, phx_report *r)
{
    size_t nl;
    int bit;
    if (L < 16) return -1;
    if (!read_fhdr(buf, L, fh)) return 0;
    nl = buf[11];
    if (16 + nl <= L) {
        int64_t loc = crc32_locate_bit(buf, 12 + nl, get32(buf + 12 + nl));
        if (loc >= 0) {
            buf[loc >> 3] ^= (uint8_t)(1u << (loc & 7));
            if (!read_fhdr(buf, L, fh)) { r->bits_fixed++; r->damaged = 1; return 0; }
            buf[loc >> 3] ^= (uint8_t)(1u << (loc & 7));
        } else if (loc == CRC_LOCATE_IN_CRC) {
            uint8_t save[4];
            memcpy(save, buf + 12 + nl, 4);
            put32(buf + 12 + nl, crc32_update(0, buf, 12 + nl));
            if (!read_fhdr(buf, L, fh)) { r->bits_fixed++; r->damaged = 1; return 0; }
            memcpy(buf + 12 + nl, save, 4);
        }
    }
    for (bit = 0; bit < 8; bit++) {
        buf[11] ^= (uint8_t)(1u << bit);
        if (!read_fhdr(buf, L, fh)) { r->bits_fixed++; r->damaged = 1; return 0; }
        buf[11] ^= (uint8_t)(1u << bit);
    }
    return -1;
}

/* Block size when the file header is gone: the largest block we can see. */
static uint32_t guess_block_size(const uint8_t *buf, uint64_t L)
{
    uint32_t best = 0;
    int64_t p = find_header(buf, L, 0, 0);
    bhdr b;
    while (p >= 0) {
        read_bhdr(buf + p, &b);
        if (b.type != BT_END && b.raw_len > best) best = b.raw_len;
        p = find_header(buf, L, (uint64_t)p + 1, 0);
    }
    return best;
}

/* Parses the (possibly damaged) data in memory. Sets *exact when the bytes
 * are now identical to what the compressor wrote. */
static void salvage(uint8_t *buf, uint64_t L, sink *out, phx_report *r, int *exact)
{
    fhdr fh;
    bhdr b, endb;
    uint64_t pos = 0;
    uint32_t B, expect = 0;
    int hdr_ok, end_found = 0;
    uint8_t *ob, *segok;
    block_dec *dec = bdec_new();

    memset(&endb, 0, sizeof endb);
    hdr_ok = !fix_fhdr(buf, L, &fh, r);
    if (hdr_ok) {
        pos = fh.len;
        B = 1u << fh.log2;
        memcpy(r->name, fh.name, sizeof fh.name);
        r->level = fh.level;
        r->block_log2 = fh.log2;
    } else {
        r->header_lost = 1;
        r->damaged = 1;
        B = guess_block_size(buf, L);
        if (!B) B = 1u << PHX_DEF_BLOCK_LOG2;
    }
    ob = (uint8_t *)xmalloc(B);
    segok = (uint8_t *)xmalloc((B >> SEG_LOG2) + 2);

    while (pos < L && !out->err) {
        uint8_t *pl;
        int bad = header_at(buf, L, pos, B, &b, r);
        /* Plausibility, so a fake header cannot make us write absurd amounts of
         * zeros: block i starts after at least i blocks of >= 31 bytes, and the
         * END total must fit the number of blocks. */
        if (!bad && (uint64_t)b.index * (PHX_BLK_HDR + 1) > pos) bad = 1;
        if (!bad && b.type == BT_END) {
            uint64_t total = b.raw_len | ((uint64_t)b.plen << 32);
            if (total > (uint64_t)b.index * B || (b.index && total <= (uint64_t)(b.index - 1) * B))
                bad = 1;
        }
        if (bad) {
            int64_t q = find_header(buf, L, pos + 1, B);
            r->damaged = 1;
            if (q < 0) break;
            r->resyncs++;
            pos = (uint64_t)q;
            continue;
        }
        if (b.type == BT_END) {
            endb = b;
            end_found = 1;
            pos += PHX_BLK_HDR;
            break;
        }
        if (b.index < expect) { /* stale copy of an earlier block - skip it */
            r->damaged = 1;
            pos += PHX_BLK_HDR + b.plen;
            continue;
        }
        if (b.index > expect) { /* whole blocks are missing */
            uint64_t gap = (uint64_t)(b.index - expect) * B;
            note_lost(r, out->n, gap);
            r->blocks_lost += b.index - expect;
            sink_zero(out, gap);
            expect = b.index;
        }
        pl = buf + pos + PHX_BLK_HDR;
        if (crc32_update(0, pl, b.plen) != b.pcrc) {
            int64_t loc = crc32_locate_bit(pl, b.plen, b.pcrc);
            r->damaged = 1;
            if (loc >= 0) {
                pl[loc >> 3] ^= (uint8_t)(1u << (loc & 7));
                r->bits_fixed++;
            }
        }
        if (crc32_update(0, pl, b.plen) == b.pcrc &&
            !bdec_decode(dec, b.type, pl, b.plen, ob, b.raw_len) &&
            crc32_update(0, ob, b.raw_len) == b.raw_crc) {
            sink_put(out, ob, b.raw_len);
            r->blocks++;
            r->by_type[b.type]++;
        } else if (bdec_salvage(dec, b.type, pl, b.plen, ob, b.raw_len, segok) > 0) {
            /* keep the healthy 16 KB segments of this block */
            uint32_t j, nseg = (b.raw_len + (uint32_t)SEG_SIZE - 1) >> SEG_LOG2;
            for (j = 0; j < nseg; j++)
                if (!segok[j]) {
                    uint32_t start = j << SEG_LOG2, len = b.raw_len - start;
                    note_lost(r, out->n + start, len < SEG_SIZE ? len : (uint32_t)SEG_SIZE);
                }
            sink_put(out, ob, b.raw_len);
            r->blocks_lost++;
        } else {
            note_lost(r, out->n, b.raw_len);
            r->blocks_lost++;
            sink_zero(out, b.raw_len);
        }
        expect++;
        pos += PHX_BLK_HDR + b.plen;
    }

    if (end_found) {
        uint64_t total = endb.raw_len | ((uint64_t)endb.plen << 32);
        if (expect < endb.index) r->blocks_lost += endb.index - expect;
        if (out->n < total) { /* the last blocks are missing */
            note_lost(r, out->n, total - out->n);
            sink_zero(out, total - out->n);
        }
        if (out->n != total || pos != L) r->damaged = 1;
        r->verified = !r->bytes_lost && out->n == total && out->crc == endb.raw_crc &&
                      expect == endb.index;
    } else {
        r->end_missing = 1;
        r->damaged = 1;
        r->verified = 0;
    }
    r->original = out->n;
    *exact = r->verified && hdr_ok && r->resyncs == 0 && pos == L;
    free(ob);
    free(segok);
    bdec_free(dec);
}

/* Loads the data, heals it, salvages it. Returns a PHX_* code. */
static int repair_path(FILE *f, uint64_t limit, heal_info *hi, sink *out, phx_report *r,
                       uint8_t **keep, uint64_t *keep_len, int *exact)
{
    uint8_t *buf;
    size_t got;
    int ex = 0;

    if (limit > (uint64_t)(size_t)-1 || !(buf = (uint8_t *)malloc((size_t)limit ? (size_t)limit : 1))) {
        phx_error("file too large to repair in memory");
        return PHX_EUSAGE;
    }
    phx_seek(f, 0);
    got = fread(buf, 1, (size_t)limit, f);
    if (got < limit) r->damaged = 1;

    /* reset statistics gathered by the failed fast path */
    r->blocks = 0;
    memset(r->by_type, 0, sizeof r->by_type);

    if (hi && hi->crc && got == limit) {
        heal_repair(buf, limit, hi, f, &r->heal);
        if (r->heal.stripes_bad || r->heal.parity_bad) r->damaged = 1;
    }
    salvage(buf, got, out, r, &ex);
    if (exact) *exact = ex;
    if (keep) {
        *keep = buf;
        *keep_len = got;
    } else {
        free(buf);
    }
    if (out->err) return PHX_EUSAGE;
    if (r->header_lost && r->blocks == 0) return PHX_EFORMAT;
    return r->verified ? PHX_OK : PHX_EDAMAGED;
}

static int open_input(const char *path, FILE **f, int64_t *fsize, heal_info *hi, phx_report *r)
{
    memset(hi, 0, sizeof *hi);
    *f = phx_fopen(path, "rb");
    if (!*f) {
        phx_error("cannot open '%s'", path);
        return -1;
    }
    *fsize = phx_fsize(*f);
    if (*fsize < 0) {
        phx_error("cannot read '%s'", path);
        fclose(*f);
        return -1;
    }
    r->file_size = (uint64_t)*fsize;
    r->recovery_found = !heal_locate(*f, *fsize, hi);
    if (r->recovery_found) {
        r->heal_k = hi->k;
        r->heal_m = hi->m;
        r->heal_s = hi->s;
        r->recovery_size = (uint64_t)*fsize - hi->L;
    }
    r->data_size = r->recovery_found ? hi->L : (uint64_t)*fsize;
    return 0;
}

int phx_decompress(const char *in_path, const char *out_path, const phx_opts *o, phx_report *r)
{
    FILE *f, *of = NULL;
    char *tmp = NULL;
    heal_info hi;
    int64_t fsize;
    sink sk;
    int rc, fr;
    double t0 = phx_now();

    memset(r, 0, sizeof *r);
    if (open_input(in_path, &f, &fsize, &hi, r)) return PHX_EUSAGE;
    if (out_path) {
        tmp = tmp_name(out_path);
        of = phx_fopen(tmp, "wb");
        if (!of) {
            phx_error("cannot create '%s'", tmp);
            fclose(f);
            heal_info_free(&hi);
            free(tmp);
            return PHX_EUSAGE;
        }
    }
    sink_init(&sk, of);
    fr = fast_decode(f, r->data_size, &sk, r,
                     o->progress && fsize > (1 << 20) && phx_stderr_is_tty(), t0);
    if (fr == 0) {
        r->verified = 1;
        rc = PHX_OK;
    } else if (fr < 0) {
        rc = PHX_EUSAGE;
    } else {
        if (of) { /* start the output again from scratch */
            fclose(of);
            of = phx_fopen(tmp, "wb");
            if (!of) phx_error("cannot create '%s'", tmp);
        }
        sink_init(&sk, of);
        rc = (tmp && !of) ? PHX_EUSAGE
                          : repair_path(f, r->data_size, r->recovery_found ? &hi : NULL, &sk, r,
                                        NULL, NULL, NULL);
    }
    fclose(f);
    heal_info_free(&hi);
    if (of && (fflush(of) || ferror(of))) rc = PHX_EUSAGE;
    if (of && fclose(of)) rc = PHX_EUSAGE;
    if (tmp) {
        if ((rc == PHX_OK || rc == PHX_EDAMAGED) && phx_replace_file(tmp, out_path)) {
            phx_error("could not rename '%s' to '%s'", tmp, out_path);
            rc = PHX_EUSAGE;
        }
        if (rc == PHX_EUSAGE || rc == PHX_EFORMAT) {
            if (sk.err) phx_error("could not write '%s' (disk full?)", out_path);
            remove(tmp);
        }
        free(tmp);
    }
    r->seconds = phx_now() - t0;
    return rc;
}

int phx_repair(const char *in_path, const char *out_path, const phx_opts *o, phx_report *r)
{
    FILE *f, *of;
    heal_info hi;
    int64_t fsize;
    sink sk;
    uint8_t *buf = NULL;
    uint64_t L = 0, rs = 0;
    int rc, exact = 0, ok;
    char *tmp;
    uint32_t k, m, s;

    memset(r, 0, sizeof *r);
    if (open_input(in_path, &f, &fsize, &hi, r)) return PHX_EUSAGE;
    sink_init(&sk, NULL);
    rc = repair_path(f, r->data_size, r->recovery_found ? &hi : NULL, &sk, r, &buf, &L, &exact);
    fclose(f);
    if (!exact) {
        free(buf);
        heal_info_free(&hi);
        if (rc == PHX_OK) rc = PHX_EDAMAGED;
        return rc == PHX_EUSAGE ? rc : (rc == PHX_EFORMAT ? rc : PHX_EDAMAGED);
    }
    /* the bytes are exactly the original again: write them + fresh recovery data */
    tmp = tmp_name(out_path);
    of = phx_fopen(tmp, "w+b");
    ok = of && !phx_write_exact(of, buf, (size_t)L);
    if (ok) {
        if (r->recovery_found) ok = !heal_append(of, L, hi.k, hi.m, hi.s, &rs);
        else if (o->recovery > 0 && heal_plan(L, o->recovery, &k, &m, &s)) {
            ok = !heal_append(of, L, k, m, s, &rs);
            r->heal_k = k;
            r->heal_m = m;
            r->heal_s = s;
        }
    }
    if (of && (fflush(of) || ferror(of))) ok = 0;
    if (of && fclose(of)) ok = 0;
    if (ok && phx_replace_file(tmp, out_path)) ok = 0;
    if (!ok) {
        phx_error("could not write '%s'", out_path);
        remove(tmp);
    }
    r->recovery_size = rs;
    r->file_size = L + rs;
    free(tmp);
    free(buf);
    heal_info_free(&hi);
    return ok ? PHX_OK : PHX_EUSAGE;
}

/* =========================== info ======================================== */

int phx_is_phx(const char *path)
{
    uint8_t h[PHX_SIG_LEN];
    FILE *f = phx_fopen(path, "rb");
    int yes;
    if (!f) return 0;
    yes = fread(h, 1, PHX_SIG_LEN, f) == PHX_SIG_LEN && !memcmp(h, SIG, PHX_SIG_LEN);
    fclose(f);
    return yes;
}

int phx_peek_name(const char *in, char *name, size_t cap)
{
    uint8_t h[300];
    fhdr fh;
    size_t got;
    FILE *f = phx_fopen(in, "rb");
    if (!f) return -1;
    got = fread(h, 1, sizeof h, f);
    fclose(f);
    if (read_fhdr(h, got, &fh) || cap == 0) return -1;
    strncpy(name, fh.name, cap - 1);
    name[cap - 1] = 0;
    return 0;
}

int phx_info(const char *in, int verbose)
{
    FILE *f;
    heal_info hi;
    int64_t fsize;
    phx_report r;
    uint8_t h[300], bh[PHX_BLK_HDR], peek[2];
    fhdr fh;
    bhdr b;
    uint64_t pos, orig = 0;
    uint32_t shown = 0, ntype[5] = { 0 }, dist[256] = { 0 };
    char s1[32], s2[32], s3[32];
    size_t got;
    int i;

    memset(&r, 0, sizeof r);
    b.type = -1;
    if (open_input(in, &f, &fsize, &hi, &r)) return PHX_EUSAGE;
    got = phx_seek(f, 0) ? 0 : fread(h, 1, sizeof h, f);
    if (read_fhdr(h, got, &fh)) {
        phx_error("'%s' is not a healthy Phoenix file (try: %s test)", in, PHX_NAME);
        fclose(f);
        heal_info_free(&hi);
        return PHX_EFORMAT;
    }
    printf("%sFile%s           %s\n", col(C_BOLD), col(C_RESET), in);
    printf("Original name  %s\n", fh.name[0] ? fh.name : "(none)");
    printf("Mode           %s\n", fh.level == LEVEL_CLASSIC ? "classic Huffman"
                                  : fh.level == LEVEL_MAX ? "context-aware (max)" : "context-aware");
    printf("Block size     %s\n", fmt_bytes(s1, (uint64_t)1 << fh.log2));
    if (verbose) printf("\n  block   type      original   compressed  ratio   context\n");
    pos = fh.len;
    for (;;) {
        if (phx_seek(f, (int64_t)pos) || fread(bh, 1, PHX_BLK_HDR, f) != PHX_BLK_HDR) break;
        if (read_bhdr(bh, &b)) break;
        if (b.type == BT_END) break;
        ntype[b.type]++;
        orig += b.raw_len;
        peek[0] = peek[1] = 0;
        if (b.type == BT_CTX && fread(peek, 1, 2, f) == 2) dist[peek[0]]++;
        if (verbose && shown < 200) {
            char ctx[48] = "";
            if (b.type == BT_CTX)
                snprintf(ctx, sizeof ctx, "d=%d, %d codebooks", peek[0],
                         (peek[1] >> (8 - CTX_K_BITS)) + 1);
            printf("  %5u   %-8s %10s %12s  %5.1f%%  %s\n", b.index, block_type_name(b.type),
                   fmt_bytes(s1, b.raw_len), fmt_bytes(s2, b.plen),
                   100.0 * b.plen / (double)b.raw_len, ctx);
            shown++;
        }
        pos += PHX_BLK_HDR + b.plen;
    }
    if (b.type != BT_END) printf("%s(the block list is damaged here - run '%s test')%s\n",
                                 col(C_YELLOW), PHX_NAME, col(C_RESET));
    printf("Original size  %s\n", fmt_bytes(s1, orig));
    printf("File size      %s  (%.1f%% of original)\n", fmt_bytes(s2, (uint64_t)fsize),
           orig ? 100.0 * (double)fsize / (double)orig : 0.0);
    printf("Blocks         %u context, %u huffman, %u stored, %u rle\n", ntype[BT_CTX],
           ntype[BT_HUFF], ntype[BT_STORED], ntype[BT_RLE]);
    for (i = 1; i < 256; i++)
        if (dist[i]) printf("               context distance %d used by %u block%s\n", i, dist[i],
                            dist[i] == 1 ? "" : "s");
    if (r.recovery_found)
        printf("Recovery       %s (%u parity stripes of %s, protects against %s of damage)\n",
               fmt_bytes(s1, r.recovery_size), hi.m, fmt_bytes(s2, hi.s),
               fmt_bytes(s3, (uint64_t)hi.m * hi.s));
    else
        printf("Recovery       none (single flipped bits can still be repaired)\n");
    fclose(f);
    heal_info_free(&hi);
    return PHX_OK;
}
