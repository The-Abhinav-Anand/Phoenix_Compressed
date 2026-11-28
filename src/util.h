/*
 * util.h - small portable helpers used by every module.
 *
 * Phoenix is plain C99 and builds with GCC, Clang, MinGW and MSVC.
 * Everything that differs between operating systems (64-bit file offsets,
 * console colours, timers) is hidden behind the functions declared here.
 */
#ifndef PHX_UTIL_H
#define PHX_UTIL_H

/* Old MinGW printf does not understand C99 formats; ask for the ANSI one. */
#if defined(__MINGW32__) && !defined(__USE_MINGW_ANSI_STDIO)
#define __USE_MINGW_ANSI_STDIO 1
#endif

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define PHX_NAME    "phoenix"
#define PHX_VERSION "1.0.0"

/* Exit codes shared by the CLI and the tests. */
enum {
    PHX_OK = 0,        /* success                                        */
    PHX_EUSAGE = 1,    /* bad arguments, I/O problem, out of memory       */
    PHX_EDAMAGED = 2,  /* file was damaged and could only be partly saved */
    PHX_EFORMAT = 3    /* not a Phoenix file / unrecoverable header       */
};

/* ---------------- memory (exit with a message when out of memory) ---------- */
void *xmalloc(size_t n);
void *xcalloc(size_t count, size_t size);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);

/* ---------------- little-endian byte helpers ------------------------------- */
static inline void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static inline void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}
static inline void put64(uint8_t *p, uint64_t v)
{
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
}
static inline uint32_t get16(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}
static inline uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
static inline uint64_t get64(const uint8_t *p)
{
    return (uint64_t)get32(p) | ((uint64_t)get32(p + 4) << 32);
}

/* ---------------- files with 64-bit offsets -------------------------------- */
FILE   *phx_fopen(const char *path, const char *mode);
int     phx_seek(FILE *f, int64_t offset);          /* absolute; 0 on success */
int64_t phx_tell(FILE *f);
int64_t phx_fsize(FILE *f);                         /* keeps the position     */
int     phx_exists(const char *path);
int     phx_is_dir(const char *path);
int     phx_replace_file(const char *tmp, const char *dst);
int     phx_read_exact(FILE *f, void *buf, size_t n);   /* 0 on success */
int     phx_write_exact(FILE *f, const void *buf, size_t n);
const char *phx_basename(const char *path);

/* ---------------- console ---------------------------------------------------- */
enum { C_RESET, C_BOLD, C_DIM, C_RED, C_GREEN, C_YELLOW, C_BLUE, C_MAGENTA, C_CYAN };
extern int phx_color;                 /* 1 when ANSI colours are enabled */
void phx_console_init(int allow_color);
const char *col(int which);           /* "" when colours are off */
int  phx_stderr_is_tty(void);

/* ---------------- formatting & time ----------------------------------------- */
char  *fmt_bytes(char buf[32], uint64_t n);   /* "1.50 MB"     */
char  *fmt_int(char buf[32], uint64_t n);     /* "1,234,567"   */
double phx_now(void);                         /* seconds, monotonic */

/* ---------------- tiny PRNG (SplitMix64) for the damage simulator ------------ */
uint64_t phx_rand(uint64_t *state);

/* ---------------- messages ---------------------------------------------------- */
#if defined(__GNUC__) || defined(__clang__)
#define PHX_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#define PHX_PRINTF(a, b)
#endif
void phx_error(const char *fmt, ...) PHX_PRINTF(1, 2);
void phx_warn(const char *fmt, ...) PHX_PRINTF(1, 2);

#endif
