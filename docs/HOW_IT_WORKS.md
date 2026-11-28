# How Phoenix works (viva notes)

Short notes to explain the project in a presentation or viva. Each part says
**what** it does, **why** it helps, and **where** it is in the code.

---

## 1. The pitch in 30 seconds

Classic Huffman gives every byte one fixed code, so it can never beat the
order-0 entropy H(X). Phoenix makes three changes:

1. **Context-aware Huffman.** It switches codebooks depending on an earlier byte, so it
   goes *below* H(X). That is 21–47% smaller than textbook Huffman on text, tables and images.
2. **Self-healing.** Checksums plus Reed–Solomon recovery data repair damaged files.
3. **Glass box.** It prints the exam-style joining table, tree and codes, and a bit-cost heatmap.

---

## 2. Classic Huffman, built properly (`huffman.c`)

| Step | How | DSA idea |
|---|---|---|
| Count frequencies | one pass over the block | array of 256 counters |
| Build the tree | pop the two smallest, join them, push the sum back | **min-heap / priority queue**, greedy |
| Ties | equal weights: the older node first (original symbols before new ones) | stable ordering by id |
| Code lengths | depth of each leaf | tree traversal |
| Limit lengths to 11 bits | JPEG Annex K: move pairs of deep leaves up while keeping the Kraft sum = 1 | Kraft inequality |
| Canonical codes | lengths → codes in a fixed order, so only the lengths are stored | sorting |
| Fast decoding | 2048-entry table: the next 11 bits index the symbol and its length | lookup table, O(1) per symbol |

Worked example (from the DSA papers): A11 B12 C13 D14 E24 → C=00 D=01 A=100 B=101
E=11, **171 bits**, against 222 bits for a 3-bit fixed code. Run
`phoenix explain "A11 B12 C13 D14 E24"` to see every step.

Why limit the lengths? With an 11-bit maximum, decoding is a single table lookup.
Without a limit, a very skewed file could need codes 30+ bits long. The cost is small:
0–1.2% more bits on our test files in classic mode, and no measurable difference in
context mode (a 12-bit limit gave the same sizes).

Why canonical codes? The decoder can rebuild the exact codes from the lengths
alone. A table therefore costs about 5 bits per used symbol, not a whole tree.

---

## 3. Innovation 1: context-aware Huffman (`context.c`)

**Idea.** In English, after `q` comes `u` almost every time. Classic Huffman still pays
the full price for `u`: 6 bits in `alice29.txt`. With a separate codebook for "after q",
`u` costs 1 bit.

**Why it beats the limit.** Classic Huffman is bounded by H(X). Coding with the
previous byte known is bounded by the *conditional* entropy H(X | previous byte),
which is always ≤ H(X). For `alice29.txt` that drops the limit from 4.57 to 3.42 bits/byte.

**Problem.** 256 contexts would mean 256 tables, and storing them costs more than they save.

**Solution in three steps:**

1. **Pick the distance d.** The context is the byte d positions back. Phoenix tries d = 1–4
   plus the most "self-similar" distance found by sampling (5–255). It ranks them by
   conditional entropy plus a model-size penalty. Text gets d=1, RGB images d=3, and
   `kppkn.gtb` gets d=64, its record length.
2. **Cluster the contexts** (greedy agglomerative merging):
   - `cost(cluster) = entropy of its symbols + bits to store its table`
   - `delta(A,B) = cost(A∪B) − cost(A) − cost(B)`
   - All pair deltas go into a **min-heap**. Pop the cheapest merge, merge, push the new
     pairs, and throw away stale heap entries using version numbers.
   - Phoenix keeps the best point with at most 64 clusters. The early merges have a
     negative delta, because they save a whole table.
3. **Polish (k-means style).** Build real Huffman codes for each cluster, move every
   context to the cluster that codes it in the fewest *real* bits, and repeat until
   nothing changes.

**What gets stored:** d, the number of codebooks k, a 256-entry context map
(context byte → codebook) and k canonical tables. Each block then uses whichever of
STORED / RLE / HUFF / CTX is smallest, so context mode never makes a block bigger.

**Decoding:** for byte i, `table = map[out[i-d]]`, then a normal table lookup.

Complexity per block (n bytes, A ≤ 64 starting clusters): histograms O(n), clustering
O(A² · 256 · log A), polishing O(iterations · A · k · 256), decoding O(n).

---

## 4. Innovation 2: self-healing (`heal.c`, `container.c`, `crc32.c`)

**Damage containment.** The file is made of independent 256 KB blocks. Each block header
holds a sync marker, the block number, its sizes, a CRC-32 of the payload and of the
original bytes, and its own CRC. Inside a block, the codes are cut into 16 KB
*segments*: the context restarts at each one, and a small directory at the end of the
block stores where each segment starts plus its CRC. Damage therefore stays in the
16 KB segments it hits. Phoenix decodes the healthy segments, zero-fills the lost
ranges, and every other byte stays at its correct offset. In our test, with no recovery
data at all, random 4 KB bursts still left 94% of the file intact on average.

The repair has three tiers, each tried in turn:

| Tier | Fixes | How | Extra space |
|---|---|---|---|
| 1. CRC syndrome | one flipped bit per header or payload | CRC is *linear*: crc(bad) XOR crc(good) depends only on the error. Each single-bit error gives a different value, so a 1-in-N search finds the bit | **none** |
| 2. Reed–Solomon erasures | up to m whole damaged stripes (bursts, bad sectors) | data = k stripes, m parity stripes P_j = Σ C[j][i]·D_i over GF(256) with a Cauchy matrix C. CRCs show which stripes are bad; solve an m×m system (Gauss–Jordan) | m/k ≈ 5% |
| 3. RS syndromes per column | scattered bad bytes in more than m stripes | each byte column is its own codeword. One error gives syndromes S_j = C[j][z]·e, and the ratio S_1/S_0 tells z | same parity |

**Why Cauchy?** Every square sub-matrix of a Cauchy matrix is invertible, so *any*
choice of up to m lost stripes can be rebuilt.

**GF(256)** means the numbers are bytes, addition is XOR, and multiplication uses
log/exp tables. Division never loses information, which normal integer bytes can't
guarantee.

**Measured:** every one of the 82,280 possible single-bit flips in the test files is
repaired. Random bursts within the budget are repaired 100% of the time.

---

## 5. Innovation 3: glass box (`explain.c`)

- `explain "A11 B12 ..."` prints the joining table (queue sorted at every step, ties
  marked), the tree with 0/1 edges, the code table, the total bits, a comparison with a
  fixed-length code, and the efficiency (entropy / average length).
- `explain FILE` prints the entropy limits, textbook vs. Phoenix, the most common bytes
  and *where context helps*, e.g. "after `h`, `e` costs 1 bit instead of 4".
- `heatmap FILE` colours each character by its cost in bits (green = cheap, red =
  expensive), in the terminal or as an HTML page. Predictable text glows green, and
  names and numbers show up red.

---

## 6. DSA concepts used

| Concept | Where |
|---|---|
| Min-heap / priority queue | Huffman tree (`huffman.c`), cluster merging with lazy deletion (`context.c`) |
| Binary tree, traversal | Huffman tree, code lengths, exam-mode tree drawing |
| Greedy algorithms | Huffman, agglomerative clustering |
| Sorting | canonical codes, candidate ranking (insertion sort, n ≤ 256) |
| Union-find style parent array | replaying the chosen merges (`context.c`) |
| Hashing / checksums | CRC-32 with slicing-by-8 tables (`crc32.c`) |
| Matrices, Gaussian elimination | Reed–Solomon rebuilding over GF(256) (`heal.c`) |
| Bit manipulation | MSB-first bit reader/writer (`bitio.h`) |
| Iterative refinement | k-means polishing of the clusters |

---

## 7. Likely questions

**Q: Why is gzip smaller on most files?**
gzip first replaces repeated strings with back-references (LZ77) and then uses Huffman.
Phoenix is a pure Huffman coder. Its gain is *inside* the Huffman stage: it beats the best
possible classic Huffman, and it beats gzip and bzip2 on `sky.bmp`.

**Q: Isn't order-1 Huffman known?**
Yes, the basic idea is. Bloom described it, and Brotli uses context clustering. Phoenix's
additions are the automatic choice of the context *distance*, the priority-queue
clustering with k-means polishing, and the combination with self-healing. The README credits each one.

**Q: What if the recovery data itself is damaged?**
Its header and CRC table are stored twice, and damaged parity stripes are simply not
used. A damaged parity stripe never harms the data.

**Q: What if more is damaged than the recovery data can fix?**
Single flipped bits are still fixed by CRC. Anything else that is lost is limited to
the 16 KB segments that were hit, or to a whole block if its header or code tables were
destroyed. `decompress` saves everything else, zero-fills the gap, lists the lost byte
ranges and exits with code 2.

**Q: Can random data get bigger?**
Only by the headers, about 30 bytes per 256 KB block. A block that doesn't compress is
stored raw.

**Q: How do you know decompression is correct?**
Every block has a CRC-32 of its original bytes, and the END record has a CRC-32 of the
whole file. If they don't match, the file is reported as damaged, never as "OK".

**Q: Why 256 KB blocks?**
They are large enough for good statistics (each block stores its own tables) and small
enough for low memory use, about 13 MB. Damage is contained at 16 KB by the segments
anyway. `-b` changes the block size.

**Q: Time complexity of plain Huffman?**
Building the tree takes O(σ log σ) with a heap (σ ≤ 256 symbols). Encoding and decoding take O(n).
