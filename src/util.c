/*
 * util.c - portable helpers (memory, files, console, time, random numbers).
 */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE           /* everything, even with -std=c99 */
#elif !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L    /* fileno, isatty, fseeko, clock_gettime */
#endif
#define _FILE_OFFSET_BITS 64        /* 64-bit off_t on 32-bit Linux */

#include "util.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <time.h>
#include <unistd.h>
#endif

/* ============================== memory ================================== */

static void out_of_memory(size_t n)
{
    fprintf(stderr, "%s: out of memory (needed %lu bytes)\n", PHX_NAME, (unsigned long)n);
    exit(PHX_EUSAGE);
}

void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) out_of_memory(n);
    return p;
}

void *xcalloc(size_t count, size_t size)
{
    void *p = calloc(count ? count : 1, size ? size : 1);
    if (!p) out_of_memory(count * size);
    return p;
}

void *xrealloc(void *p, size_t n)
{
    void *q = realloc(p, n ? n : 1);
    if (!q) out_of_memory(n);
    return q;
}

char *xstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = (char *)xmalloc(n);
    memcpy(d, s, n);
    return d;
}

/* ============================== files =================================== */

FILE *phx_fopen(const char *path, const char *mode)
{
    return fopen(path, mode);
}

int phx_seek(FILE *f, int64_t offset)
{
#ifdef _WIN32
    return _fseeki64(f, offset, SEEK_SET);
#else
    return fseeko(f, (off_t)offset, SEEK_SET);
#endif
}

int64_t phx_tell(FILE *f)
{
#ifdef _WIN32
    return _ftelli64(f);
#else
    return (int64_t)ftello(f);
#endif
}

int64_t phx_fsize(FILE *f)
{
    int64_t pos = phx_tell(f), size;
    if (pos < 0) return -1;
#ifdef _WIN32
    if (_fseeki64(f, 0, SEEK_END) != 0) return -1;
#else
    if (fseeko(f, 0, SEEK_END) != 0) return -1;
#endif
    size = phx_tell(f);
    if (phx_seek(f, pos) != 0) return -1;
    return size;
}

int phx_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

int phx_is_dir(const char *path)
{
#ifdef _WIN32
    struct _stat64 st;
    if (_stat64(path, &st)) return 0;
    return (st.st_mode & _S_IFDIR) != 0;
#else
    struct stat st;
    if (stat(path, &st)) return 0;
    return S_ISDIR(st.st_mode);
#endif
}

int phx_replace_file(const char *tmp, const char *dst)
{
#ifdef _WIN32
    /* rename() on Windows refuses to overwrite, so use the Win32 call. */
    return MoveFileExA(tmp, dst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED) ? 0 : -1;
#else
    return rename(tmp, dst);
#endif
}

int phx_read_exact(FILE *f, void *buf, size_t n)
{
    return fread(buf, 1, n, f) == n ? 0 : -1;
}

int phx_write_exact(FILE *f, const void *buf, size_t n)
{
    return fwrite(buf, 1, n, f) == n ? 0 : -1;
}

const char *phx_basename(const char *path)
{
    const char *b = path, *p;
    for (p = path; *p; p++)
        if (*p == '/' || *p == '\\' || *p == ':') b = p + 1;
    return b;
}

/* ============================== console ================================= */

int phx_color = 0;

static int stream_is_tty(FILE *f)
{
#ifdef _WIN32
    return _isatty(_fileno(f));
#else
    return isatty(fileno(f));
#endif
}

int phx_stderr_is_tty(void)
{
    return stream_is_tty(stderr);
}

void phx_console_init(int allow_color)
{
    const char *force = getenv("CLICOLOR_FORCE");
    phx_color = 0;
    if (!allow_color || getenv("NO_COLOR")) return;
    if (force && force[0] && strcmp(force, "0")) { /* colours even into a pipe */
        phx_color = 1;
        return;
    }
    if (!stream_is_tty(stdout)) return;
#ifdef _WIN32
    {
        /* Windows 10+ understands ANSI escapes once VT processing is on. */
        HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD mode = 0;
        if (h == INVALID_HANDLE_VALUE || !GetConsoleMode(h, &mode)) return;
        if (!SetConsoleMode(h, mode | 0x0004 /* ENABLE_VIRTUAL_TERMINAL_PROCESSING */)) return;
        h = GetStdHandle(STD_ERROR_HANDLE);
        if (h != INVALID_HANDLE_VALUE && GetConsoleMode(h, &mode))
            SetConsoleMode(h, mode | 0x0004);
    }
#endif
    phx_color = 1;
}

const char *col(int which)
{
    static const char *codes[] = {
        "\x1b[0m", "\x1b[1m", "\x1b[2m", "\x1b[31m", "\x1b[32m",
        "\x1b[33m", "\x1b[34m", "\x1b[35m", "\x1b[36m"
    };
    if (!phx_color || which < 0 || which > C_CYAN) return "";
    return codes[which];
}

/* ============================== formatting ============================== */

char *fmt_bytes(char buf[32], uint64_t n)
{
    static const char *unit[] = { "B", "KB", "MB", "GB", "TB" };
    double v = (double)n;
    int u = 0;
    if (n < 1024) {
        snprintf(buf, 32, "%u B", (unsigned)n);
        return buf;
    }
    while (v >= 1024.0 && u < 4) {
        v /= 1024.0;
        u++;
    }
    snprintf(buf, 32, "%.2f %s", v, unit[u]);
    return buf;
}

char *fmt_int(char buf[32], uint64_t n)
{
    char tmp[32];
    int len = 0, i, out = 0;
    do {
        tmp[len++] = (char)('0' + (int)(n % 10));
        n /= 10;
    } while (n);
    for (i = len - 1; i >= 0; i--) {
        buf[out++] = tmp[i];
        if (i > 0 && i % 3 == 0) buf[out++] = ',';
    }
    buf[out] = 0;
    return buf;
}

double phx_now(void)
{
#ifdef _WIN32
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

uint64_t phx_rand(uint64_t *state)
{
    uint64_t z = (*state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

/* ============================== messages ================================ */

void phx_error(const char *fmt, ...)
{
    va_list ap;
    fflush(stdout);
    fprintf(stderr, "%s%s: error:%s ", col(C_RED), PHX_NAME, col(C_RESET));
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

void phx_warn(const char *fmt, ...)
{
    va_list ap;
    fflush(stdout);
    fprintf(stderr, "%s%s: warning:%s ", col(C_YELLOW), PHX_NAME, col(C_RESET));
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}
