/*
 * explain.h - "glass box" features: exam-style Huffman walkthrough, file
 * analysis, bit-cost heatmap and benchmark.
 */
#ifndef PHX_EXPLAIN_H
#define PHX_EXPLAIN_H

#include <stddef.h>

/* "A:11,B:12,C:13" or "A11 B12 C13" -> joining table, tree, codes, totals */
int explain_freqs(const char *spec);
/* frequencies taken from a piece of text, plus the encoded message */
int explain_text(const char *text);
/* entropy limits, classic vs context-aware, where context helps */
int explain_file(const char *path, int level, int block_log2);
/* colour every byte by how many bits it costs; html_out may be NULL */
int heatmap(const char *path, const char *html_out, size_t max_show, int level, int block_log2);
/* compare entropy limits, classic Huffman and Phoenix on files */
int bench(int nfiles, const char *const *files, int block_log2);

#endif
