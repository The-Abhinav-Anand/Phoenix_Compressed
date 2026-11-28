# Phoenix: a self-healing, context-aware Huffman compressor

Phoenix is a file compressor written in plain C (C99, no external libraries).
It compresses and restores **any** file (text, images, binaries) with Huffman
coding. It also adds three features that classic Huffman projects don't have:

1. **Context-aware Huffman.** Instead of one codebook for the whole file, Phoenix keeps up
   to 64 codebooks and picks one from an earlier byte. It also works out by itself
   *which* earlier byte predicts best: the previous letter for text, 3 bytes back for
   RGB pixels, the record length for tables. This beats the theoretical limit of
   classic Huffman on 10 of the 11 test files below.
2. **Self-healing files.** Every `.phx` file carries Reed–Solomon recovery data and
   CRC-32 checksums. Damaged files are repaired automatically. If the damage is too
   heavy, only the 16 KB pieces it hit are lost, and the rest comes back at the right
   offsets.
3. **Glass-box mode.** For any input, Phoenix can print the exam-style Huffman *joining
   table*, the tree and the codes. For any file, it can draw a heatmap of how many bits
   each character costs.

![Self-healing demo: compress, destroy 2000 bytes, get the file back](docs/img/selfheal.png)

<details><summary>Same demo as text</summary>

```text
$ phoenix compress alice29.txt
Compressed alice29.txt -> alice29.txt.phx
  148.52 KB -> 70.53 KB (47.5% of the original) in 0.01 s
  compressed data 66.29 KB + recovery data 4.24 KB (rebuilds up to 6 damaged regions of 531 B)
  context modelling: 22.9% smaller than classic Huffman (19.72 KB saved)

$ phoenix damage alice29.txt.phx --burst 2000 -q       # destroy 2000 bytes in a row
$ phoenix decompress alice29.txt-damaged.phx -o restored.txt
Damage found and repaired in alice29.txt-damaged.phx
  recovery data: 5 damaged regions found, 5 rebuilt
Decompressed alice29.txt-damaged.phx -> restored.txt (148.52 KB, verified with CRC-32) in 0.00 s
```
</details>

---

## Results

Sizes are complete `.phx` files as a percentage of the original, with every header
and checksum included but no recovery data (`-r 0`). The default recovery data is 5% of
the compressed size, which adds 2–3 points to the Phoenix column (for example,
alice29.txt goes from 44.6% to 47.5%). The *order-0 limit* is the Shannon entropy
H(X), the best that **any** classic Huffman code can reach.

| File | What it is | Size | Order-0 limit | Textbook Huffman | **Phoenix** | gzip -9 | bzip2 -9 |
|---|---|---:|---:|---:|---:|---:|---:|
| alice29.txt | English novel | 149 KB | 57.1% | 57.8% | **44.6%** | 35.6% | 28.4% |
| lcet10.txt | technical text | 417 KB | 58.4% | 58.8% | **45.3%** | 33.8% | 25.2% |
| plrabn12.txt | poetry | 471 KB | 56.6% | 57.2% | **43.7%** | 40.3% | 30.2% |
| html | web page | 100 KB | 65.0% | 65.7% | **44.2%** | 13.3% | 12.3% |
| urls.10K | list of URLs | 686 KB | 65.7% | 66.0% | **52.1%** | 31.4% | 23.5% |
| geo.protodata | binary records | 116 KB | 88.3% | 89.1% | **51.7%** | 12.7% | 12.3% |
| kppkn.gtb | game table (64-byte records) | 180 KB | 31.8% | 32.5% | **24.8%** | 20.4% | 19.7% |
| paper-100k.pdf | PDF | 100 KB | 94.9% | 95.9% | **88.7%** | 79.3% | 81.0% |
| fireworks.jpeg | JPEG photo | 120 KB | 99.7% | 100.3% | **100.1%** | 99.9% | 100.0% |
| `samples/sky.bmp` | bitmap image | 188 KB | 94.7% | 95.4% | **51.0%** | 87.2% | 85.9% |
| `samples/sensor_log.csv` | ESP32-style sensor log | 111 KB | 44.6% | 45.5% | **29.8%** | 20.6% | 17.0% |

What the numbers show:

- **Phoenix goes below the order-0 limit on 10 of the 11 files.** Classic Huffman can
  never do that, because it codes every byte on its own. The exception is the JPEG,
  which is already compressed and gets stored as is.
- It is **21–47% smaller than textbook Huffman** on text, tables and images. On the
  PDF it is 7% smaller, and on the JPEG it gains nothing.
- On `kppkn.gtb` Phoenix found the 64-byte record length by itself. On both bitmaps
  it found that each byte matches the one 3 positions back (RGB pixels).
- On the bitmap `sky.bmp` it beats both gzip and bzip2.
- gzip and bzip2 are better on most files, and that is expected. They are not pure Huffman
  coders: they first replace repeated strings (LZ77) or sort the text (BWT), and only
  then use Huffman. Phoenix improves the **Huffman stage itself**. The same idea is used
  for literals inside Google's Brotli, and it could replace the Huffman stage of a
  DEFLATE-style compressor.

![Phoenix finds that a bitmap's bytes depend on the byte 3 positions back (RGB pixels)](docs/img/sky.png)

The test files come from the standard Canterbury/Snappy test set; `sky.bmp` and
`sensor_log.csv` are in `samples/`. You can rerun everything with `phoenix bench FILE...`.

Measured speed on a 2-core cloud VM: context-aware compression runs at 20–45 MB/s on
text and about 5 MB/s on dense binary data. `--classic` runs at about 90 MB/s, and
decompression at 100–200 MB/s. Normal compression and decompression use about 13 MB
of memory, whatever the file size.

---

## Building

Linux / macOS (gcc or clang):

```sh
make            # builds ./phoenix
make test       # unit tests, self-healing torture test, end-to-end tests
```

Windows (MinGW-w64 gcc, e.g. from MSYS2, Code::Blocks or Dev-C++): double-click
`build.bat`, or run

```bat
gcc -std=c99 -O2 -D__USE_MINGW_ANSI_STDIO=1 -o phoenix.exe src\*.c -lm
```

Visual Studio (Developer Command Prompt): `cl /O2 /D_CRT_SECURE_NO_WARNINGS src\*.c /Fe:phoenix.exe`.
CMake also works: `cmake -B build && cmake --build build`. Our own tests use gcc,
clang and MinGW-w64; we did not test MSVC.

There are no dependencies. The code builds with `-Wall -Wextra -Wpedantic` without
warnings on gcc 13 (64- and 32-bit), clang 18 and the MinGW-w64 compiler for Windows.

---

## Usage

| Command | What it does |
|---|---|
| `phoenix compress FILE` | compress into `FILE.phx` (`-o` to choose a name) |
| `phoenix decompress FILE.phx` | restore the original; damage is repaired automatically |
| `phoenix test FILE.phx` | check every checksum without writing anything |
| `phoenix repair FILE.phx` | fix a damaged `.phx` file in place |
| `phoenix info FILE.phx -v` | list the blocks, codebooks and recovery data |
| `phoenix explain "A11 B12 C13 D14 E24"` | Huffman step by step, exactly as in the exam |
| `phoenix explain --text "ABRACADABRA"` | same, with frequencies taken from a text |
| `phoenix explain FILE` | entropy limits, classic vs. context-aware, where context helps |
| `phoenix heatmap FILE [--html out.html]` | colour every character by its cost in bits |
| `phoenix bench FILE...` | compare with textbook Huffman and the entropy limit |
| `phoenix damage FILE.phx [--burst N] [--flips N] [--bytes N]` | make a corrupted copy (demo) |

Options: `--classic` (one table per block, fastest), `--max` (slower, larger blocks),
`-r N` (recovery data in percent, default 5, `0` = none), `-b KB` (block size),
`-f` (overwrite), `-q` (quiet), `--no-color`. Exit codes: `0` ok, `1` usage or I/O
error, `2` the file was damaged and only partly recovered, `3` not a Phoenix file.

If you run `phoenix` with no arguments, it opens an **interactive menu**, so you can
also double-click `phoenix.exe` on Windows. File paths can be dragged into the window.

### Exam mode

![Exam mode: joining table, tree and codes](docs/img/exam.png)

<details><summary>Same output as text</summary>

```text
$ phoenix explain "A11 B12 C13 D14 E24"
Joining table (always join the two smallest; the smaller one goes left = 0)
  Step | Queue (sorted)                     | Two smallest       | New node
     1 | A11 B12 C13 D14 E24                | A11 + B12          | 23
     2 | C13 D14 [23] E24                   | C13 + D14          | 27
     3 | [23] E24 [27]                      | [23] + E24         | 47
     4 | [27] [47]                          | [27] + [47]        | 74 (root)

Huffman tree (left edge = 0, right edge = 1)
[74]
 |-0- [27]
 |     |-0- C (13)  00
 |     `-1- D (14)  01
 `-1- [47]
       |-0- [23]
       |     |-0- A (11)  100
       |     `-1- B (12)  101
       `-1- E (24)  11
...
  Total    |        74 |      |      |         171 bits
  fixed-length code: 3 bits x 74 = 222 bits  ->  Huffman saves 23.0%
```
</details>

### Heatmap

`phoenix heatmap FILE` colours every character by the bits its code costs. Predictable
letters are green, and surprises (capitals, rare letters, punctuation) are red.
`--html out.html` writes the same view as a web page.

![Bit-cost heatmap of Alice in Wonderland](docs/img/heatmap.png)

---

## How it works

```mermaid
flowchart LR
    A[input file] --> B[256 KB blocks]
    B --> C{cheapest of}
    C --> D[stored]
    C --> E[RLE]
    C --> F[classic Huffman]
    C --> G[context-aware Huffman]
    D & E & F & G --> H[block header with CRC-32s]
    H --> I[Reed-Solomon recovery data]
    I --> J[.phx file]
```

1. **Blocks.** The file is cut into 256 KB blocks. Each block gets the cheapest of four
   encodings, so random or already-compressed data is stored as is and never grows
   beyond the small headers.
2. **Classic Huffman, done properly.** A min-heap builds the tree, the same as the
   joining table. Code lengths are limited to 11 bits (JPEG Annex K method), and the
   codes are *canonical*, so a table costs about 5 bits per symbol. Decoding uses one
   2048-entry table lookup per symbol.
3. **Context-aware Huffman.** Phoenix measures which earlier byte (distance 1–255)
   predicts the next byte best. It then groups the 256 possible context values into at most
   64 clusters. Greedy agglomerative merging with a **priority queue** of merge costs
   does this: `cost = entropy + table size`, and two clusters are merged while that saves
   bits. A k-means style pass then polishes the result with the real code lengths.
4. **Self-healing.** The compressed data is split into k stripes, and m parity stripes are
   computed with a Reed–Solomon (Cauchy) code over GF(2^8). The repair works in three tiers:
   - any m damaged stripes are rebuilt by solving a small linear system;
   - scattered byte errors are located and fixed column by column from the syndromes;
   - a single flipped bit anywhere is located from its CRC-32 *syndrome*. This needs no
     recovery data at all.

   Each block carries a block number and its own CRCs, and it is coded in 16 KB
   segments that can be decoded on their own. When damage is beyond repair, only the
   16 KB segments it touched are lost. Phoenix writes zeros in their place, so every
   other byte keeps its correct offset.

The full explanation, with the likely viva questions, is in [docs/HOW_IT_WORKS.md](docs/HOW_IT_WORKS.md).
The byte-level file format is in [docs/FORMAT.md](docs/FORMAT.md).

---

## Testing

`make test` runs three suites:

| Suite | What it checks |
|---|---|
| `tests/unit.c` | 82,800+ checks: CRC vectors, bit I/O, the DSA exam answers (171, 225 and 203 bits), length limiting with Fibonacci weights, table round trips, every block type, segment salvage, Reed–Solomon rebuilding |
| `tests/selfheal.c` | flips **every single bit** of four compressed files one at a time (82,280 cases, 100% restored exactly); random bursts, scattered bytes and bit flips within the recovery budget (100%); damage beyond repair with no recovery data (no crash; with 4 KB bursts, 94% of the file is still saved on average); truncated files and garbage |
| `tests/run_tests.sh` | 382 end-to-end checks of the program: 10 kinds of data × 11 sizes (0 bytes to 700 KB, block edges) × 3 modes, all block sizes, file naming, overwrite protection, exit codes, menu |

The decoder was also fuzzed with libFuzzer, with AddressSanitizer and UBSan switched on:
12 million random block payloads (normal and segment-salvage decoding) and about
100,000 mutated `.phx` files ran without a crash.
The code was also checked with a 4.3 GB file (for 64-bit offsets) and on a 32-bit build.

---

## Project structure

```text
src/
  huffman.c    min-heap, tree, length limiting, canonical codes, decode tables
  context.c    context-distance search, priority-queue clustering, k-means polish
  block.c      the four block encodings (stored / RLE / Huffman / context)
  container.c  .phx file format, streaming compress/decompress, repair path
  heal.c       GF(256) arithmetic and the Reed-Solomon recovery data
  crc32.c      CRC-32 and the single-bit error locator
  bitio.h      bit reader / writer (MSB first, like codes written on paper)
  explain.c    exam mode, file analysis, heatmap, benchmark
  main.c       command line and interactive menu
  util.c       portable files, colours, timing
tests/         unit tests, self-healing torture test, end-to-end script
docs/          how it works (viva notes), file format
samples/       alice29.txt, sky.bmp, sensor_log.csv for demos
demo/          scripted demo (demo.sh / demo.bat)
```

---

## What is new here, and what is not

Huffman coding is 70+ years old, so it is worth being precise:

| Idea | Prior art | What Phoenix adds |
|---|---|---|
| Order-1 (context) Huffman | described by Charles Bloom (2016), used for literals in Brotli; at least one GitHub project uses one tree per previous byte | automatic choice of the context *distance* (1–255), clustering with a priority queue + k-means refinement, and falling back block by block |
| Recovery data | PAR2, RAR recovery records, tardigrade (zstd) | inside a Huffman format, with per-block CRCs, Cauchy Reed–Solomon, column-wise error correction and resync |
| CRC single-bit correction | known in networking | applied to every header and payload, so a flipped bit needs no recovery data |
| Huffman visualisers | websites that draw trees | exam-style joining table with tie notes, and a bit-cost heatmap of real files (in the spirit of GLTR) |

We could not find another Huffman compressor that combines these. Each building
block is credited above.

---

## Limitations and future work

- Phoenix is a pure entropy coder. Adding an LZ77 or BWT stage *before* the
  context-aware Huffman would be the next step to compete with gzip and bzip2.
- One file at a time; for folders, make a `.zip`/`.tar` first.
- Repair loads the compressed file into memory (normal decompression streams).
- Recovery data fixes overwritten or corrupted bytes, not inserted or deleted ones.
- Single-threaded.

---

## Team

Data Structures & Algorithms lab project.

- Abhinav Anand
- Arnav Agrawal

Licensed under the MIT License (see [LICENSE](LICENSE)). `samples/alice29.txt`
is *Alice's Adventures in Wonderland* (Lewis Carroll, 1865, public domain) from the
Canterbury Corpus.
