/*
 * heal.h - self-healing recovery data (Reed-Solomon erasure code over GF(256)).
 *
 * The compressed data (length L) is viewed as k equal "stripes" of s bytes.
 * We store m parity stripes; parity j, byte x is
 *        P_j[x] = sum over i of  C[j][i] * D_i[x]        (arithmetic in GF(256))
 * where C is a Cauchy matrix. Every square sub-matrix of a Cauchy matrix is
 * invertible, so ANY m damaged stripes can be rebuilt (found via their CRCs).
 * If more than m stripes are hit by small scattered damage, each byte column
 * is an RS codeword on its own and a single wrong byte per column can be
 * located and fixed from two syndromes.
 */
#ifndef PHX_HEAL_H
#define PHX_HEAL_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* ---- Galois field GF(2^8), polynomial x^8+x^4+x^3+x^2+1 (0x11D) ---- */
void    gf_init(void);
uint8_t gf_mul(uint8_t a, uint8_t b);
uint8_t gf_inv(uint8_t a);            /* a != 0 */

#define RS_MAX_K 128                  /* data stripes   */
#define RS_MAX_M 64                   /* parity stripes */

uint8_t rs_coef(uint32_t j, uint32_t i);  /* Cauchy matrix entry C[j][i] */

/* row[x] ^= C[j][i] * stripe[x] for all x < s */
void rs_accumulate(uint8_t *row, const uint8_t *stripe, size_t s, uint32_t j, uint32_t i);

/* data = k stripes of s bytes (zero padded). Rebuilds every stripe with
 * bad[i] != 0 using parity rows prow[j] that have pok[j] != 0.
 * Returns 0 on success, -1 if there are more bad stripes than good parity. */
int rs_rebuild(uint8_t *data, uint32_t k, size_t s, const int *bad, const uint8_t *const *prow,
               const int *pok, uint32_t m);

/* Fixes columns that contain exactly one wrong byte (in a bad stripe).
 * Needs >= 2 good parity rows. Returns the number of bytes corrected. */
uint64_t rs_fix_columns(uint8_t *data, uint32_t k, size_t s, const int *bad,
                        const uint8_t *const *prow, const int *pok, uint32_t m);

/* ---- the recovery section stored after the compressed data ---- */
#define RHDR_SIZE 40

typedef struct {
    uint32_t  k, m, s;      /* stripes, parity stripes, stripe size        */
    uint64_t  L;            /* number of protected bytes                   */
    uint32_t *crc;          /* k + m stripe CRCs (NULL if unreadable)      */
    int64_t   parity_off;   /* file offset of the first parity stripe      */
} heal_info;

typedef struct {
    uint32_t stripes_bad;     /* data stripes whose CRC failed              */
    uint32_t stripes_fixed;   /* of those, how many are now correct         */
    uint32_t parity_bad;      /* damaged parity stripes (harmless)          */
    uint64_t bytes_fixed;     /* bytes corrected by the column method       */
} heal_report;

/* Choose k, m, s for L bytes and a target percentage. Returns 0 if no
 * recovery data should be written. */
int heal_plan(uint64_t L, int percent, uint32_t *k, uint32_t *m, uint32_t *s);

/* f must be open for reading and writing ("w+b") and hold L bytes of
 * compressed data; appends the recovery section. Returns 0 on success. */
int heal_append(FILE *f, uint64_t L, uint32_t k, uint32_t m, uint32_t s, uint64_t *written);

/* Finds and validates the recovery section of a file of size fsize.
 * Returns 0 if found (hi filled), -1 otherwise. */
int  heal_locate(FILE *f, int64_t fsize, heal_info *hi);
void heal_info_free(heal_info *hi);

/* Repairs buf (L bytes) in place. Returns 0 if every stripe is now correct,
 * 1 if some damage remains, -1 if the recovery data could not be used. */
int heal_repair(uint8_t *buf, uint64_t L, const heal_info *hi, FILE *f, heal_report *rep);

#endif
