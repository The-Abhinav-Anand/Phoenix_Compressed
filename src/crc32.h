/*
 * crc32.h - CRC-32 (the same checksum used by ZIP, PNG and gzip) plus a
 * single-bit error locator used by the self-healing code.
 */
#ifndef PHX_CRC32_H
#define PHX_CRC32_H

#include <stddef.h>
#include <stdint.h>

/* Usage: crc = crc32_update(0, data, n); crc = crc32_update(crc, more, m); */
uint32_t crc32_update(uint32_t crc, const void *data, size_t n);

#define CRC_LOCATE_CLEAN     (-3)  /* data already matches the checksum      */
#define CRC_LOCATE_IN_CRC    (-2)  /* the stored checksum itself has 1 bad bit */
#define CRC_LOCATE_NOT_FOUND (-1)  /* damage is not a single flipped bit       */

/*
 * If `data` differs from the data that produced `expected` in exactly one
 * bit, return the index of that bit (byte = index / 8, mask = 1 << index % 8).
 * Works because CRC is linear: crc(a) ^ crc(b) depends only on a ^ b, and
 * CRC-32 gives every single-bit error a different "syndrome".
 */
int64_t crc32_locate_bit(const uint8_t *data, size_t n, uint32_t expected);

#endif
