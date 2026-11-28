/*
 * main.c - command line interface and interactive menu for Phoenix.
 *
 *   phoenix compress FILE          ->  FILE.phx
 *   phoenix decompress FILE.phx    ->  FILE  (repairs damage automatically)
 *   phoenix                        ->  interactive menu
 *
 * Run "phoenix help" for every command and option.
 */
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "block.h"
#include "container.h"
#include "explain.h"
#include "util.h"

/* ============================ options ===================================== */

typedef struct {
    const char *cmd;
    const char *pos[64];     /* positional arguments */
    int         npos;
    const char *out;
    const char *html;
    const char *freq, *text;
    int         force, quiet, verbose;
    int         level;
    int         recovery;    /* -1 = default */
    int         block_kb;    /* 0 = default */
    long        flips, bytes, burst;
    long        show_bytes;
    uint64_t    seed;
    int         seed_set;
} args_t;

static void usage(void)
{
    printf("%sPhoenix %s%s - self-healing, context-aware Huffman compression\n\n", col(C_BOLD),
           PHX_VERSION, col(C_RESET));
    printf("Usage: %s <command> [options]\n\n", PHX_NAME);
    printf("Commands:\n"
           "  compress   FILE        compress FILE into FILE.phx             (alias: c)\n"
           "  decompress FILE.phx    restore the original, repairing damage  (alias: d, x)\n"
           "  test       FILE.phx    check a file without writing anything   (alias: t)\n"
           "  repair     FILE.phx    fix a damaged .phx file in place        (alias: r)\n"
           "  info       FILE.phx    show what is inside a .phx file         (alias: i)\n"
           "  explain    WHAT        Huffman step by step (exam style) or file analysis\n"
           "  heatmap    FILE        colour every character by its cost in bits\n"
           "  bench      FILE...     compare with classic Huffman and the entropy limit\n"
           "  damage     FILE.phx    make a corrupted copy (to demo self-healing)\n"
           "  help                   show this help\n\n");
    printf("Options:\n"
           "  -o FILE          output file name\n"
           "  -f, --force      overwrite existing files\n"
           "  -q, --quiet      print only errors\n"
           "  --classic        classic Huffman only (one table per block, fastest)\n"
           "  --max            slower: 1 MB blocks and a wider search for the context model\n"
           "  -r, --recovery N recovery data in percent (default %d, 0 = none)\n"
           "  -b, --block KB   block size in KB: 4..16384, a power of two (default 256)\n"
           "  -v, --verbose    more detail (info: list every block)\n"
           "  --no-color       plain output\n\n",
           PHX_DEF_RECOVERY);
    printf("explain:  %s explain \"A:11 B:12 C:13 D:14 E:24\"   frequencies (exam style)\n"
           "          %s explain --text \"ABRACADABRA\"         frequencies from a text\n"
           "          %s explain notes.txt                    analyse a real file\n",
           PHX_NAME, PHX_NAME, PHX_NAME);
    printf("heatmap:  --html OUT.html  write a web page instead,  --bytes N  how much to show\n");
    printf("damage:   --flips N  flip N random bits,  --bytes N  overwrite N random bytes,\n"
           "          --burst N  overwrite N bytes in a row,  --seed S  repeatable damage\n\n");
    printf("Run %s without arguments for an interactive menu.\n", PHX_NAME);
}

static int ends_with(const char *s, const char *suffix)
{
    size_t a = strlen(s), b = strlen(suffix), i;
    if (a < b) return 0;
    for (i = 0; i < b; i++)
        if (tolower((unsigned char)s[a - b + i]) != tolower((unsigned char)suffix[i])) return 0;
    return 1;
}

static long parse_num(const char *opt, const char *v, long lo, long hi, int *bad)
{
    char *end;
    long x;
    if (!v) {
        phx_error("option %s needs a value", opt);
        *bad = 1;
        return 0;
    }
    x = strtol(v, &end, 10);
    if (end == v || *end || x < lo || x > hi) {
        phx_error("option %s: '%s' is not a number from %ld to %ld", opt, v, lo, hi);
        *bad = 1;
        return 0;
    }
    return x;
}

static int parse_args(int argc, char **argv, args_t *a)
{
    int i, bad = 0;
    memset(a, 0, sizeof *a);
    a->level = LEVEL_SMART;
    a->recovery = -1;
    a->show_bytes = 4000;
    a->cmd = argv[1];
    for (i = 2; i < argc && !bad; i++) {
        const char *s = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
#define TAKE() (i++, v)
        if (!strcmp(s, "-o") || !strcmp(s, "--output")) {
            if (!v) { phx_error("-o needs a file name"); bad = 1; }
            a->out = TAKE();
        } else if (!strcmp(s, "-f") || !strcmp(s, "--force")) a->force = 1;
        else if (!strcmp(s, "-q") || !strcmp(s, "--quiet")) a->quiet = 1;
        else if (!strcmp(s, "-v") || !strcmp(s, "--verbose")) a->verbose = 1;
        else if (!strcmp(s, "--classic") || !strcmp(s, "-1")) a->level = LEVEL_CLASSIC;
        else if (!strcmp(s, "--smart")) a->level = LEVEL_SMART;
        else if (!strcmp(s, "--max") || !strcmp(s, "-9")) a->level = LEVEL_MAX;
        else if (!strcmp(s, "--no-color") || !strcmp(s, "--no-colour")) ;
        else if (!strcmp(s, "--no-recovery")) a->recovery = 0;
        else if (!strcmp(s, "-r") || !strcmp(s, "--recovery"))
            a->recovery = (int)parse_num(s, TAKE(), 0, 50, &bad);
        else if (!strcmp(s, "-b") || !strcmp(s, "--block")) {
            long kb = parse_num(s, TAKE(), 4, 16384, &bad);
            if (!bad && (kb & (kb - 1))) {
                phx_error("block size must be a power of two (4, 8, 16, ... 16384)");
                bad = 1;
            }
            a->block_kb = (int)kb;
        } else if (!strcmp(s, "--html")) {
            if (!v) { phx_error("--html needs a file name"); bad = 1; }
            a->html = TAKE();
        } else if (!strcmp(s, "--freq")) {
            if (!v) { phx_error("--freq needs a list like \"A:11 B:12\""); bad = 1; }
            a->freq = TAKE();
        } else if (!strcmp(s, "--text") || !strcmp(s, "-t")) {
            if (!v) { phx_error("--text needs some text"); bad = 1; }
            a->text = TAKE();
        } else if (!strcmp(s, "--flips")) a->flips = parse_num(s, TAKE(), 1, 100000000L, &bad);
        else if (!strcmp(s, "--bytes")) {
            long x = parse_num(s, TAKE(), 1, 2000000000L, &bad);
            a->bytes = x;
            a->show_bytes = x;
        } else if (!strcmp(s, "--burst")) a->burst = parse_num(s, TAKE(), 1, 2000000000L, &bad);
        else if (!strcmp(s, "--seed")) {
            a->seed = (uint64_t)parse_num(s, TAKE(), 0, 2000000000L, &bad);
            a->seed_set = 1;
        } else if (!strcmp(s, "-h") || !strcmp(s, "--help")) {
            a->cmd = "help";
        } else if (s[0] == '-' && s[1]) {
            phx_error("unknown option '%s' (see '%s help')", s, PHX_NAME);
            bad = 1;
        } else if (a->npos < 64) {
            a->pos[a->npos++] = s;
        }
#undef TAKE
    }
    return bad ? -1 : 0;
}

static int cmd_is(const char *c, const char *a, const char *b, const char *d)
{
    return !strcmp(c, a) || (b && !strcmp(c, b)) || (d && !strcmp(c, d));
}

static const char *g_exists = NULL; /* set when we refused to overwrite (for the menu) */

static int check_out(const char *out, int force)
{
    if (!force && phx_exists(out)) {
        phx_error("'%s' already exists (use -f to overwrite or -o to pick another name)", out);
        g_exists = out;
        return -1;
    }
    return 0;
}

static int check_input(const char *path)
{
    if (phx_is_dir(path)) {
        phx_error("'%s' is a folder - Phoenix works on one file at a time "
                  "(put the folder in a .zip or .tar first)", path);
        return -1;
    }
    if (!phx_exists(path)) {
        phx_error("cannot open '%s' (no such file?)", path);
        return -1;
    }
    return 0;
}

static int need_input(const args_t *a, int count)
{
    int i;
    if (a->npos < count) {
        phx_error("missing file name (see '%s help')", PHX_NAME);
        return -1;
    }
    for (i = 0; i < count; i++)
        if (check_input(a->pos[i])) return -1;
    return 0;
}

static void make_opts(const args_t *a, phx_opts *o)
{
    int lg = a->level == LEVEL_MAX ? 20 : PHX_DEF_BLOCK_LOG2; /* --max: 1 MB blocks */
    if (a->block_kb) {
        lg = 10;
        while ((1 << (lg - 10)) < a->block_kb) lg++;
    }
    o->level = a->level;
    o->block_log2 = lg;
    o->recovery = a->recovery < 0 ? PHX_DEF_RECOVERY : a->recovery;
    o->recovery_min = a->recovery < 0 ? PHX_RECOVERY_MIN : 0; /* explicit -r always applies */
    o->progress = !a->quiet;
}

/* ============================ reports ===================================== */

static void print_damage(const phx_report *r)
{
    char s1[32], s2[32];
    int i;
    if (r->heal.stripes_bad)
        printf("  recovery data: %u damaged region%s found, %u rebuilt\n", r->heal.stripes_bad,
               r->heal.stripes_bad == 1 ? "" : "s", r->heal.stripes_fixed);
    if (r->heal.bytes_fixed)
        printf("  recovery data: %llu scattered byte%s corrected\n",
               (unsigned long long)r->heal.bytes_fixed, r->heal.bytes_fixed == 1 ? "" : "s");
    if (r->heal.parity_bad)
        printf("  %u piece%s of the recovery data itself %s damaged (harmless)\n", r->heal.parity_bad,
               r->heal.parity_bad == 1 ? "" : "s", r->heal.parity_bad == 1 ? "was" : "were");
    if (r->bits_fixed)
        printf("  fixed %u flipped bit%s using CRC syndromes\n", r->bits_fixed,
               r->bits_fixed == 1 ? "" : "s");
    if (r->resyncs)
        printf("  skipped %u destroyed region%s and found the next block again\n", r->resyncs,
               r->resyncs == 1 ? "" : "s");
    if (r->header_lost) printf("  the file header was destroyed (block size was guessed)\n");
    if (r->end_missing) printf("  the end of the file is missing (truncated?)\n");
    if (r->bytes_lost) {
        printf("  %slost %s of the original%s, filled with zero bytes:\n", col(C_RED),
               fmt_bytes(s1, r->bytes_lost), col(C_RESET));
        for (i = 0; i < r->nlost; i++)
            printf("    bytes %llu .. %llu  (%s)\n", (unsigned long long)r->lost_off[i],
                   (unsigned long long)(r->lost_off[i] + r->lost_len[i] - 1),
                   fmt_bytes(s2, r->lost_len[i]));
    }
}

static void print_compress_report(const char *in, const char *out, const phx_report *r)
{
    char s1[32], s2[32], s3[32];
    double pct = r->original ? 100.0 * (double)r->file_size / (double)r->original : 0;
    printf("%sCompressed%s %s -> %s\n", col(C_GREEN), col(C_RESET), in, out);
    printf("  %s -> %s (%.1f%% of the original) in %.2f s\n", fmt_bytes(s1, r->original),
           fmt_bytes(s2, r->file_size), pct, r->seconds);
    if (r->recovery_size)
        printf("  compressed data %s + recovery data %s (rebuilds up to %u damaged regions of %s)\n",
               fmt_bytes(s1, r->data_size), fmt_bytes(s2, r->recovery_size), r->heal_m,
               fmt_bytes(s3, r->heal_s));
    else if (r->data_size < PHX_RECOVERY_MIN)
        printf("  no recovery data: file too small to be worth it (use -r 5 to add it anyway)\n");
    else
        printf("  no recovery data (single flipped bits can still be repaired)\n");
    if (r->blocks && r->blocks == r->by_type[BT_STORED] && r->original >= 1024)
        printf("  this data looks already compressed or random, so it was stored as is\n");
    else if (r->level != LEVEL_CLASSIC && r->classic_size > r->data_size)
        printf("  context modelling: %.1f%% smaller than classic Huffman (%s saved)\n",
               100.0 * (1.0 - (double)r->data_size / (double)r->classic_size),
               fmt_bytes(s3, r->classic_size - r->data_size));
    else if (r->level != LEVEL_CLASSIC && r->by_type[BT_HUFF])
        printf("  context modelling found no extra structure here, classic Huffman was used\n");
    if (r->original < 1024)
        printf("  note: very small files get bigger - headers and checksums take about 80 bytes\n");
}

/* ============================ commands ==================================== */

static char *default_restore_name(const char *in)
{
    char stored[256], *out;
    size_t n = strlen(in);
    if (ends_with(in, ".phx") && n > 4) {
        out = xstrdup(in);
        out[n - 4] = 0;
        return out;
    }
    if (!phx_peek_name(in, stored, sizeof stored) && stored[0] && !strchr(stored, '/') &&
        !strchr(stored, '\\') && !strchr(stored, ':') && strcmp(stored, ".") && strcmp(stored, "..")) {
        size_t dir = (size_t)(phx_basename(in) - in);
        out = (char *)xmalloc(dir + strlen(stored) + 1);
        memcpy(out, in, dir);
        strcpy(out + dir, stored);
        if (strcmp(out, in)) return out;
        free(out);
    }
    out = (char *)xmalloc(n + 5);
    sprintf(out, "%s.out", in);
    return out;
}

static int do_compress(const args_t *a)
{
    phx_opts o;
    phx_report r;
    char *out;
    int rc;
    if (need_input(a, 1)) return PHX_EUSAGE;
    make_opts(a, &o);
    if (a->out) out = xstrdup(a->out);
    else {
        out = (char *)xmalloc(strlen(a->pos[0]) + 5);
        sprintf(out, "%s.phx", a->pos[0]);
    }
    if (!strcmp(out, a->pos[0])) {
        phx_error("input and output are the same file");
        free(out);
        return PHX_EUSAGE;
    }
    if (check_out(out, a->force)) {
        free(out);
        return PHX_EUSAGE;
    }
    if (phx_is_phx(a->pos[0]) && !a->quiet)
        phx_warn("'%s' is already a Phoenix file - compressing it again will not make it smaller",
                 a->pos[0]);
    rc = phx_compress(a->pos[0], out, &o, &r);
    if (rc == PHX_OK && !a->quiet) print_compress_report(a->pos[0], out, &r);
    free(out);
    return rc;
}

static int do_decompress(const args_t *a, int test_only)
{
    phx_opts o;
    phx_report r;
    char *out = NULL, s1[32];
    int rc;
    if (need_input(a, 1)) return PHX_EUSAGE;
    make_opts(a, &o);
    if (!test_only) {
        out = a->out ? xstrdup(a->out) : default_restore_name(a->pos[0]);
        if (!strcmp(out, a->pos[0])) {
            phx_error("input and output are the same file");
            free(out);
            return PHX_EUSAGE;
        }
        if (check_out(out, a->force)) {
            free(out);
            return PHX_EUSAGE;
        }
    }
    rc = phx_decompress(a->pos[0], out, &o, &r);
    if (rc == PHX_EFORMAT) {
        phx_error("'%s' is not a Phoenix file (or nothing in it could be recognised)", a->pos[0]);
    } else if (rc == PHX_OK || rc == PHX_EDAMAGED) {
        if (r.damaged && !a->quiet) {
            printf("%s%s%s %s\n", col(rc == PHX_OK ? C_YELLOW : C_RED),
                   rc == PHX_OK && !test_only ? "Damage found and repaired in" : "Damage found in",
                   col(C_RESET), a->pos[0]);
            print_damage(&r);
            if (rc == PHX_OK && !r.heal.stripes_bad && !r.bits_fixed && !r.resyncs)
                printf("  (only unexpected extra bytes; the content itself was fine)\n");
        }
        if (!a->quiet) {
            if (test_only) {
                if (rc == PHX_OK && !r.damaged)
                    printf("%sOK%s %s  (%s, %u block%s, every CRC matches%s)\n", col(C_GREEN), col(C_RESET),
                           a->pos[0], fmt_bytes(s1, r.original), r.blocks, r.blocks == 1 ? "" : "s",
                           r.recovery_found ? ", recovery data present" : "");
                else if (rc == PHX_OK)
                    printf("%sRepairable%s: every byte can be restored. Run '%s repair %s' to fix the file.\n",
                           col(C_YELLOW), col(C_RESET), PHX_NAME, a->pos[0]);
                else
                    printf("%sDamaged%s: %s cannot be recovered; '%s decompress' will save the rest.\n",
                           col(C_RED), col(C_RESET), fmt_bytes(s1, r.bytes_lost), PHX_NAME);
            } else if (rc == PHX_OK) {
                printf("%sDecompressed%s %s -> %s (%s, verified with CRC-32) in %.2f s\n", col(C_GREEN),
                       col(C_RESET), a->pos[0], out, fmt_bytes(s1, r.original), r.seconds);
            } else {
                printf("%sPartly recovered%s: wrote %s to %s (missing parts are zero bytes)\n",
                       col(C_YELLOW), col(C_RESET), fmt_bytes(s1, r.original), out);
            }
        }
    }
    free(out);
    return rc;
}

static int do_repair(const args_t *a)
{
    phx_opts o;
    phx_report r;
    const char *out;
    int rc;
    if (need_input(a, 1)) return PHX_EUSAGE;
    make_opts(a, &o);
    o.recovery = a->recovery < 0 ? 0 : a->recovery; /* only add recovery data if asked */
    out = a->out ? a->out : a->pos[0];
    if (a->out && strcmp(a->out, a->pos[0]) && check_out(a->out, a->force)) return PHX_EUSAGE;
    rc = phx_repair(a->pos[0], out, &o, &r);
    if (a->quiet) return rc;
    if (rc == PHX_OK) {
        if (!r.damaged) printf("%sHealthy%s: %s has no damage%s\n", col(C_GREEN), col(C_RESET), a->pos[0],
                               strcmp(out, a->pos[0]) ? " (copied)" : "");
        else {
            printf("%sRepaired%s %s -> %s\n", col(C_GREEN), col(C_RESET), a->pos[0], out);
            print_damage(&r);
            printf("  the file is byte-for-byte identical to the original again\n");
        }
    } else if (rc == PHX_EDAMAGED) {
        printf("%sCannot fully repair%s %s:\n", col(C_RED), col(C_RESET), a->pos[0]);
        print_damage(&r);
        printf("  use '%s decompress %s' to save everything that is left\n", PHX_NAME, a->pos[0]);
    } else if (rc == PHX_EFORMAT) {
        phx_error("'%s' is not a Phoenix file", a->pos[0]);
    }
    return rc;
}

static int do_explain(const args_t *a)
{
    int lg = PHX_DEF_BLOCK_LOG2;
    if (a->freq) return explain_freqs(a->freq);
    if (a->text) return explain_text(a->text);
    if (a->npos < 1) {
        phx_error("tell me what to explain, e.g. %s explain \"A11 B12 C13\"", PHX_NAME);
        return PHX_EUSAGE;
    }
    if (phx_is_dir(a->pos[0])) return check_input(a->pos[0]) ? PHX_EUSAGE : PHX_OK;
    if (phx_exists(a->pos[0])) return explain_file(a->pos[0], a->level, lg);
    /* not a file: read the arguments as "A11 B12 ..." */
    {
        char buf[4096];
        size_t n = 0;
        int i;
        for (i = 0; i < a->npos && n < sizeof buf - 2; i++) {
            size_t l = strlen(a->pos[i]);
            if (n + l + 2 >= sizeof buf) break;
            memcpy(buf + n, a->pos[i], l);
            n += l;
            buf[n++] = ' ';
        }
        buf[n] = 0;
        return explain_freqs(buf);
    }
}

static int do_damage(const args_t *a)
{
    FILE *f;
    int64_t size;
    uint8_t *buf;
    uint64_t seed, st;
    long i, burst = a->burst;
    char *out;
    if (need_input(a, 1)) return PHX_EUSAGE;
    f = phx_fopen(a->pos[0], "rb");
    if (!f || (size = phx_fsize(f)) <= 0) {
        phx_error("cannot read '%s'", a->pos[0]);
        if (f) fclose(f);
        return PHX_EUSAGE;
    }
    buf = (uint8_t *)xmalloc((size_t)size);
    if (phx_read_exact(f, buf, (size_t)size)) {
        phx_error("cannot read '%s'", a->pos[0]);
        fclose(f);
        free(buf);
        return PHX_EUSAGE;
    }
    fclose(f);
    if (a->out) out = xstrdup(a->out);
    else {
        size_t n = strlen(a->pos[0]);
        out = (char *)xmalloc(n + 16);
        if (ends_with(a->pos[0], ".phx")) {
            memcpy(out, a->pos[0], n - 4);
            strcpy(out + n - 4, "-damaged.phx");
        } else sprintf(out, "%s-damaged", a->pos[0]);
    }
    if (strcmp(out, a->pos[0]) && check_out(out, a->force)) {
        free(out);
        free(buf);
        return PHX_EUSAGE;
    }
    seed = a->seed_set ? a->seed : (uint64_t)(phx_now() * 1e6);
    st = seed;
    if (!a->flips && !a->bytes && !burst) /* default: one 512-byte burst, like a bad sector */
        burst = size > 4096 ? 512 : (long)(size / 8 + 1);
    if (!a->quiet) printf("%sDamaging%s %s (seed %llu):\n", col(C_YELLOW), col(C_RESET), a->pos[0],
                          (unsigned long long)seed);
    for (i = 0; i < a->flips; i++) {
        uint64_t bit = phx_rand(&st) % ((uint64_t)size * 8);
        buf[bit >> 3] ^= (uint8_t)(1u << (bit & 7));
        if (!a->quiet && i < 10) printf("  flipped bit %llu (byte %llu)\n", (unsigned long long)(bit & 7),
                                        (unsigned long long)(bit >> 3));
    }
    if (!a->quiet && a->flips > 10) printf("  ... %ld bits flipped in total\n", a->flips);
    for (i = 0; i < a->bytes; i++) {
        uint64_t pos = phx_rand(&st) % (uint64_t)size;
        buf[pos] = (uint8_t)(buf[pos] ^ (1 + phx_rand(&st) % 255));
        if (!a->quiet && i < 10) printf("  changed byte %llu\n", (unsigned long long)pos);
    }
    if (!a->quiet && a->bytes > 10) printf("  ... %ld random bytes changed in total\n", a->bytes);
    if (burst) {
        uint64_t len = (uint64_t)burst < (uint64_t)size ? (uint64_t)burst : (uint64_t)size;
        uint64_t pos = phx_rand(&st) % ((uint64_t)size - len + 1), j;
        for (j = 0; j < len; j++) buf[pos + j] = (uint8_t)phx_rand(&st);
        if (!a->quiet) printf("  overwrote %llu bytes in a row at offset %llu\n", (unsigned long long)len,
                              (unsigned long long)pos);
    }
    f = phx_fopen(out, "wb");
    if (!f || phx_write_exact(f, buf, (size_t)size) || fclose(f)) {
        phx_error("cannot write '%s'", out);
        free(out);
        free(buf);
        return PHX_EUSAGE;
    }
    if (!a->quiet) printf("Damaged copy written to %s\nNow try:  %s decompress %s -o restored\n", out,
                          PHX_NAME, out);
    free(out);
    free(buf);
    return PHX_OK;
}

static int run(int argc, char **argv)
{
    args_t a;
    const char *c;
    int lg = PHX_DEF_BLOCK_LOG2;
    if (argc < 2) {
        usage();
        return PHX_EUSAGE;
    }
    if (parse_args(argc, argv, &a)) return PHX_EUSAGE;
    c = a.cmd;
    if (a.block_kb) {
        lg = 10;
        while ((1 << (lg - 10)) < a.block_kb) lg++;
    }
    if (cmd_is(c, "compress", "c", "-c")) return do_compress(&a);
    if (cmd_is(c, "decompress", "d", "x") || !strcmp(c, "-d")) return do_decompress(&a, 0);
    if (cmd_is(c, "test", "t", "verify")) return do_decompress(&a, 1);
    if (cmd_is(c, "repair", "r", NULL)) return do_repair(&a);
    if (cmd_is(c, "info", "i", NULL)) return need_input(&a, 1) ? PHX_EUSAGE : phx_info(a.pos[0], a.verbose);
    if (cmd_is(c, "explain", "e", NULL)) return do_explain(&a);
    if (cmd_is(c, "heatmap", NULL, NULL))
        return need_input(&a, 1) ? PHX_EUSAGE
                                 : heatmap(a.pos[0], a.html,
                                           a.html ? (size_t)(a.bytes ? a.bytes : 262144) : (size_t)a.show_bytes,
                                           a.level, lg);
    if (cmd_is(c, "bench", "b", NULL))
        return need_input(&a, a.npos ? a.npos : 1) ? PHX_EUSAGE : bench(a.npos, a.pos, lg);
    if (cmd_is(c, "damage", NULL, NULL)) return do_damage(&a);
    if (cmd_is(c, "help", "-h", "--help")) {
        usage();
        return PHX_OK;
    }
    if (cmd_is(c, "version", "--version", "-V")) {
        printf("%s %s\n", PHX_NAME, PHX_VERSION);
        return PHX_OK;
    }
    phx_error("unknown command '%s' (see '%s help')", c, PHX_NAME);
    return PHX_EUSAGE;
}

/* ============================ interactive menu ============================ */

static int read_line(const char *prompt, char *buf, size_t cap)
{
    size_t n;
    char *p;
    printf("%s", prompt);
    fflush(stdout);
    if (!fgets(buf, (int)cap, stdin)) return -1;
    n = strlen(buf);
    while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ' || buf[n - 1] == '\t'))
        buf[--n] = 0;
    p = buf;
    while (*p == ' ' || *p == '\t') p++;
    /* drag-and-drop adds quotes on Windows ('...' or "...") */
    if ((*p == '"' || *p == '\'') && n > 1 && buf[n - 1] == *p) {
        buf[n - 1] = 0;
        p++;
    }
    memmove(buf, p, strlen(p) + 1);
#ifndef _WIN32
    { /* macOS/Linux terminals escape spaces in dropped paths as "\ " */
        char *r = buf, *w = buf;
        while (*r) {
            if (r[0] == '\\' && r[1] == ' ') r++;
            *w++ = *r++;
        }
        *w = 0;
    }
#endif
    return 0;
}

static void pause_menu(void)
{
    char tmp[8];
    read_line("\nPress Enter to go back to the menu...", tmp, sizeof tmp);
}

static void banner(void)
{
    printf("%s", col(C_YELLOW));
    printf("   ___  _                      _\n");
    printf("  | _ \\| |_   ___  ___  _ _   (_)__ __\n");
    printf("  |  _/| ' \\ / _ \\/ -_)| ' \\  | |\\ \\ /\n");
    printf("  |_|  |_||_|\\___/\\___||_||_| |_|/_\\_\\\n");
    printf("%s", col(C_RESET));
    printf("  %sself-healing, context-aware Huffman compression%s  v%s\n\n", col(C_DIM), col(C_RESET),
           PHX_VERSION);
}

static int menu(void)
{
    char choice[64], f1[1024], f2[1024], extra[1024];
    for (;;) {
        char *av[12];
        int ac = 0;
        banner();
        printf("  1) Compress a file\n"
               "  2) Decompress a file\n"
               "  3) Test a .phx file\n"
               "  4) Repair a damaged .phx file\n"
               "  5) Explain Huffman step by step (exam style)\n"
               "  6) Analyse a file\n"
               "  7) Bit-cost heatmap\n"
               "  8) Damage a .phx file (self-healing demo)\n"
               "  9) Help\n"
               "  0) Exit\n\n");
        if (read_line("Choose an option: ", choice, sizeof choice)) return PHX_OK;
        av[ac++] = (char *)PHX_NAME;
        switch (choice[0]) {
        case '0': case 'q': case 'Q':
            return PHX_OK;
        case '1':
            if (read_line("File to compress: ", f1, sizeof f1) || !f1[0]) continue;
            av[ac++] = (char *)"compress";
            av[ac++] = f1;
            read_line("Output name (Enter = add .phx): ", f2, sizeof f2);
            if (f2[0]) { av[ac++] = (char *)"-o"; av[ac++] = f2; }
            read_line("Mode: Enter = context-aware, c = classic Huffman: ", extra, sizeof extra);
            if (extra[0] == 'c' || extra[0] == 'C') av[ac++] = (char *)"--classic";
            break;
        case '2':
            if (read_line("File to decompress (.phx): ", f1, sizeof f1) || !f1[0]) continue;
            av[ac++] = (char *)"decompress";
            av[ac++] = f1;
            read_line("Output name (Enter = original name): ", f2, sizeof f2);
            if (f2[0]) { av[ac++] = (char *)"-o"; av[ac++] = f2; }
            break;
        case '3': case '4':
            if (read_line("The .phx file: ", f1, sizeof f1) || !f1[0]) continue;
            av[ac++] = (char *)(choice[0] == '3' ? "test" : "repair");
            av[ac++] = f1;
            break;
        case '5':
            printf("Type symbols with frequencies (e.g.  A11 B12 C13 D14 E24)\n"
                   "or start with a quote to use a text (e.g.  \"ABRACADABRA)\n");
            if (read_line("> ", f1, sizeof f1) || !f1[0]) continue;
            av[ac++] = (char *)"explain";
            if (f1[0] == '"' || f1[0] == '\'') {
                av[ac++] = (char *)"--text";
                av[ac++] = f1 + 1;
            } else {
                av[ac++] = (char *)"--freq";
                av[ac++] = f1;
            }
            break;
        case '6':
            if (read_line("File to analyse: ", f1, sizeof f1) || !f1[0]) continue;
            av[ac++] = (char *)"explain";
            av[ac++] = f1;
            break;
        case '7':
            if (read_line("File: ", f1, sizeof f1) || !f1[0]) continue;
            av[ac++] = (char *)"heatmap";
            av[ac++] = f1;
            read_line("Save as a web page? Enter = no, or type a name like heat.html: ", f2, sizeof f2);
            if (f2[0]) { av[ac++] = (char *)"--html"; av[ac++] = f2; }
            break;
        case '8':
            if (read_line("The .phx file to damage (a copy is made): ", f1, sizeof f1) || !f1[0]) continue;
            av[ac++] = (char *)"damage";
            av[ac++] = f1;
            read_line("How? Enter = one 512-byte burst, b N = N bytes in a row, f N = flip N bits: ",
                      extra, sizeof extra);
            if ((extra[0] == 'b' || extra[0] == 'f') && extra[1] == ' ' && extra[2]) {
                av[ac++] = (char *)(extra[0] == 'b' ? "--burst" : "--flips");
                av[ac++] = extra + 2;
            }
            break;
        case '9':
            av[ac++] = (char *)"help";
            break;
        default:
            continue;
        }
        printf("\n");
        g_exists = NULL;
        if (run(ac, av) == PHX_EUSAGE && g_exists) {
            char yn[16], shown[1100];
            snprintf(shown, sizeof shown, "Overwrite %s? (y/N): ", g_exists);
            if (!read_line(shown, yn, sizeof yn) && (yn[0] == 'y' || yn[0] == 'Y')) {
                av[ac++] = (char *)"-f";
                run(ac, av);
            }
        }
        pause_menu();
        printf("\n");
    }
}

int main(int argc, char **argv)
{
    int i, j, color = 1;
    /* global option: strip it so "phoenix --no-color" still opens the menu */
    for (i = j = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--no-color") || !strcmp(argv[i], "--no-colour")) color = 0;
        else argv[j++] = argv[i];
    }
    argc = j;
    phx_console_init(color);
    if (argc < 2) return menu();
    return run(argc, argv);
}
