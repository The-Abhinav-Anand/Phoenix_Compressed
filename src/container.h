/*
 * container.h - the .phx file format and the high-level operations.
 *
 *   [file header] [block 0] [block 1] ... [END record] [recovery section]
 *
 * File header : "\x89PHX\r\n\x1a\n", version, level, log2(block size),
 *               name length, original file name, CRC-32
 * Block       : 30-byte header + payload (see block.h). The header carries
 *               the block number, sizes, a CRC of the payload, a CRC of the
 *               original bytes and its own CRC.
 * END record  : a block header of type END holding the total size and the
 *               CRC-32 of the whole original file.
 * Recovery    : optional Reed-Solomon data protecting everything before it.
 * Full byte-level description: docs/FORMAT.md
 */
#ifndef PHX_CONTAINER_H
#define PHX_CONTAINER_H

#include <stdint.h>

#include "heal.h"

#define PHX_SIG_LEN        8
#define PHX_BLK_HDR        30
#define PHX_MIN_BLOCK_LOG2 12   /* 4 KB  */
#define PHX_MAX_BLOCK_LOG2 24   /* 16 MB */
#define PHX_DEF_BLOCK_LOG2 18   /* 256 KB */
#define PHX_DEF_RECOVERY   5    /* percent */
#define PHX_RECOVERY_MIN   4096 /* default: no recovery data for tiny files */
#define PHX_MAX_LOST       16   /* lost ranges remembered for the report */

typedef struct {
    int level;       /* LEVEL_CLASSIC, LEVEL_SMART or LEVEL_MAX           */
    int block_log2;  /* block size = 2^block_log2 bytes                  */
    int recovery;    /* recovery data in percent of the compressed size  */
    int recovery_min;/* skip recovery data below this compressed size    */
    int progress;    /* draw a progress bar on stderr                    */
} phx_opts;

typedef struct {
    /* sizes and statistics */
    uint64_t original;          /* size of the original file              */
    uint64_t file_size;         /* size of the .phx file                  */
    uint64_t data_size;         /* .phx without the recovery section      */
    uint64_t recovery_size;
    uint32_t blocks;
    uint32_t by_type[5];        /* number of blocks of each type          */
    uint64_t classic_size;      /* size the same file would have in classic mode */
    uint32_t ctx_dist_count[256];
    int      level, block_log2;
    uint32_t heal_k, heal_m, heal_s;
    double   seconds;
    char     name[256];         /* original file name stored in the file  */
    /* damage found by decompress / test / repair */
    int         damaged;
    int         recovery_found;
    heal_report heal;
    uint32_t    bits_fixed;     /* single flipped bits repaired           */
    uint32_t    resyncs;        /* times we had to search for the next block */
    uint32_t    blocks_lost;
    uint64_t    bytes_lost;
    int         end_missing;    /* END record never found (truncated?)    */
    int         header_lost;    /* file header could not be read          */
    int         verified;       /* every CRC matched                      */
    int         nlost;
    uint64_t    lost_off[PHX_MAX_LOST], lost_len[PHX_MAX_LOST];
} phx_report;

int phx_compress(const char *in, const char *out, const phx_opts *o, phx_report *r);
/* out == NULL only tests the file. */
int phx_decompress(const char *in, const char *out, const phx_opts *o, phx_report *r);
int phx_repair(const char *in, const char *out, const phx_opts *o, phx_report *r);
int phx_info(const char *in, int verbose);
int phx_peek_name(const char *in, char *name, size_t cap);
int phx_is_phx(const char *path);

#endif
