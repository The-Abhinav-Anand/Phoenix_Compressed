# The .phx file format (version 1)

All multi-byte integers are **little-endian**. Bit fields inside payloads are
written **most significant bit first**, so a code written as `101` appears in
the file as the bits 1, 0, 1.

```text
[file header] [block 0] [block 1] ... [block n-1] [END record] [recovery section]
                                                                 (optional)
```

---

## File header (16 + N bytes)

| Offset | Size | Field |
|---:|---:|---|
| 0 | 8 | signature `89 50 48 58 0D 0A 1A 0A`  (`\x89PHX\r\n\x1a\n`) |
| 8 | 1 | format version = 1 |
| 9 | 1 | level used: 0 = classic, 1 = context-aware, 2 = max (informational) |
| 10 | 1 | log2 of the block size, 12–24 (4 KB – 16 MB) |
| 11 | 1 | N = length of the original file name (0–255) |
| 12 | N | original file name, without any folder |
| 12+N | 4 | CRC-32 of bytes 0 … 11+N |

The signature copies the idea of PNG's. `0x89` reveals transfers that strip the 8th
bit, `\r\n` reveals line-ending conversion, `0x1A` stops `type` on DOS, and the final
`\n` reveals LF → CRLF conversion.

---

## Block record (30-byte header + payload)

| Offset | Size | Field |
|---:|---:|---|
| 0 | 4 | sync marker `B7 50 48 42` |
| 4 | 1 | type: 0 = END, 1 = STORED, 2 = RLE, 3 = HUFF, 4 = CTX |
| 5 | 1 | reserved, 0 |
| 6 | 4 | block number: 0, 1, 2, … |
| 10 | 4 | original length n (1 … block size; only the last block may be shorter) |
| 14 | 4 | payload length (1 … n) |
| 18 | 4 | CRC-32 of the n original bytes |
| 22 | 4 | CRC-32 of the payload |
| 26 | 4 | CRC-32 of header bytes 0 … 25 |

The payload follows immediately.

### END record

The END record has the same 30-byte layout and no payload. Its type is 0 and its
block number is the number of blocks. Bytes 10–13 hold the low and bytes 14–17 the
high 32 bits of the total original size. Bytes 18–21 hold the CRC-32 of the whole
original file, bytes 22–25 are 0, and bytes 26–29 hold the header CRC.

---

## Payloads

| Type | Payload |
|---|---|
| STORED | the n original bytes |
| RLE | 1 byte, repeated n times |
| HUFF | code-length table · Huffman codes of the n bytes · zero padding to a byte · segment directory |
| CTX | d (8 bits) · k − 1 (6 bits) · context map · k code-length tables · codes · zero padding · segment directory |

**Segments.** A block is coded in segments of 16 KB (16384 bytes of original data).
Segment j holds bytes 16384·j up to 16384·(j+1) − 1. Every segment can be decoded on
its own once the tables are known.

**CTX details.** The context map has 256 entries of w = ⌈log2 k⌉ bits each (w = 0 when
k = 1), and entry c is the codebook used after context byte c. Byte i is coded with the
table `map[c]`, where c = x[i − d], or c = 0 for the first d bytes of each segment
(`i mod 16384 < d`). Contexts therefore never reach back into another segment or block.
The distance d runs from 1 to 255 and k from 1 to 64.

**Segment directory.** It is present only when the block has 2 or more segments
(n > 16384). It comes after the zero padding and is byte-aligned:

```text
for every segment j:   u32  bit offset of its first code, counted from the start of the payload
                       u32  CRC-32 of the segment's original bytes
then:                  u32  CRC-32 of the directory bytes above
```

Its size is 8·S + 4 bytes for S segments: 132 bytes for a full 256 KB block.

### Code-length table

```text
used - 1                       8 bits   (used = number of symbols with a code, 1..256)
for each used symbol s, in increasing order:
    gamma(s - prev)            Elias-gamma code, prev starts at -1
    length - 1                 4 bits   (lengths 1..11)
```

Elias-gamma for v ≥ 1 writes ⌊log2 v⌋ zero bits and then v in binary. For example,
1 → `1`, 2 → `010` and 5 → `00101`.

The lengths must form a **complete** prefix code (Kraft sum = 1). The only exception
is a table with a single symbol of length 1.

**Canonical codes** follow the DEFLATE rule: shorter codes come first, and within the
same length, smaller byte values come first.

```text
code = 0
for len = 1 .. 11:  code = (code + count[len-1]) << 1;  next[len] = code
for s = 0 .. 255:   if length[s]: code[s] = next[length[s]]++
```

A decoder must reject invalid tables and codes. It must also check that each segment
starts at the bit offset given in the directory, that decoding the n symbols uses
exactly the space before the directory (less than 8 bits of padding), and that the
CRC-32 of the output matches.

---

## Recovery section (optional)

```text
RHDR | CRC table | parity stripes | CRC table (copy) | RHDR (copy)
```

The protected data is everything before the recovery section: L bytes, viewed as
k stripes of s bytes each (k = ⌈L / s⌉, with the last stripe zero-padded).

**RHDR (40 bytes)**

| Offset | Size | Field |
|---:|---:|---|
| 0 | 4 | `PHXR` |
| 4 | 1 | version = 1 |
| 5 | 1 | m = number of parity stripes (1–64) |
| 6 | 2 | 0 |
| 8 | 4 | k = number of data stripes (1–128) |
| 12 | 4 | s = stripe size in bytes |
| 16 | 8 | L = number of protected bytes |
| 24 | 4 | CRC-32 of the CRC table |
| 28 | 8 | 0 |
| 36 | 4 | CRC-32 of RHDR bytes 0 … 35 |

**CRC table.** This holds k + m CRC-32 values: one per data stripe (over its real,
unpadded bytes), then one per parity stripe.

**Parity.** Over GF(2^8) with the polynomial x^8 + x^4 + x^3 + x^2 + 1 (0x11D):

```text
P_j[x] = XOR over i of  C[j][i] * D_i[x]       C[j][i] = 1 / (j XOR (255 - i))
```

C is a Cauchy matrix, so any m lost data stripes can be rebuilt from any m intact
parity stripes. The section is found from the RHDR copy at the very end of the file,
or from the first RHDR if that copy is damaged.

**Choosing the parameters** (the encoder's choice; decoders read them from RHDR):
k = min(128, ⌈L / 512⌉), then s = ⌈L / k⌉, then m = round(percent · k / 100),
kept between 1 and 64. With the default settings, recovery data is only written when
L ≥ 4096.

---

## Reading strategy (what `decompress` does)

1. Look for the recovery section. If it is found, L is known.
2. **Fast path:** stream through the blocks and check every CRC. If everything matches,
   including the END record and the whole-file CRC, the output is done.
3. **Repair path**, taken on any mismatch:
   1. Load the L protected bytes and find bad stripes with their CRCs. Rebuild up to m
      of them (Reed–Solomon erasures). If more are bad, first correct single bad bytes
      column by column using the syndromes.
   2. Parse the blocks again. A header or payload with a single flipped bit is located
      by its CRC syndrome and fixed. A header that can't be fixed is skipped: the reader
      searches forward for the next sync marker with a valid header CRC.
   3. If a payload is still damaged, every 16 KB segment is decoded on its own from
      the directory, and kept if its CRC matches.
   4. Whatever is still missing (bad segments, or whole blocks whose header or tables
      were destroyed) is written as zeros of the right length, so later data keeps its
      offsets. The lost ranges are reported, with exit code 2.
