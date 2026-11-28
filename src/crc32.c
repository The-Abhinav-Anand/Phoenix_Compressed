/*
 * crc32.c - table-driven CRC-32 (reflected polynomial 0xEDB88320).
 *
 * The update uses "slicing-by-8": eight lookup tables let us consume eight
 * bytes per step, which is several times faster than one byte per step.
 */
#include "crc32.h"

#define POLY 0xEDB88320u

static uint32_t T[8][256];
static int ready = 0;

static void crc_init(void)
{
    uint32_t i, c;
    int k, t;
    for (i = 0; i < 256; i++) {
        c = i;
        for (k = 0; k < 8; k++) c = (c & 1) ? (c >> 1) ^ POLY : c >> 1;
        T[0][i] = c;
    }
    for (i = 0; i < 256; i++)
        for (t = 1; t < 8; t++) T[t][i] = (T[t - 1][i] >> 8) ^ T[0][T[t - 1][i] & 0xFF];
    ready = 1;
}

uint32_t crc32_update(uint32_t crc, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    if (!ready) crc_init();
    crc = ~crc;
    while (n >= 8) {
        uint32_t a = crc ^ ((uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
                            ((uint32_t)p[3] << 24));
        uint32_t b = (uint32_t)p[4] | ((uint32_t)p[5] << 8) | ((uint32_t)p[6] << 16) |
                     ((uint32_t)p[7] << 24);
        crc = T[7][a & 0xFF] ^ T[6][(a >> 8) & 0xFF] ^ T[5][(a >> 16) & 0xFF] ^ T[4][a >> 24] ^
              T[3][b & 0xFF] ^ T[2][(b >> 8) & 0xFF] ^ T[1][(b >> 16) & 0xFF] ^ T[0][b >> 24];
        p += 8;
        n -= 8;
    }
    while (n--) crc = T[0][(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

int64_t crc32_locate_bit(const uint8_t *data, size_t n, uint32_t expected)
{
    /*
     * syndrome = crc(received) ^ crc(original) = L(error pattern), where L is
     * the linear part of CRC. A single flipped bit at index q contributes
     * L(e_q) = step^(N-1-q)(POLY), so we walk q downwards from the last bit,
     * applying one "shift register step" each time, until it matches.
     */
    uint32_t s = crc32_update(0, data, n) ^ expected, v = POLY;
    int64_t q;
    if (s == 0) return CRC_LOCATE_CLEAN;
    if ((s & (s - 1)) == 0) return CRC_LOCATE_IN_CRC;
    for (q = (int64_t)n * 8 - 1; q >= 0; q--) {
        if (v == s) return q;
        v = (v & 1) ? (v >> 1) ^ POLY : v >> 1;
    }
    return CRC_LOCATE_NOT_FOUND;
}
