#!/bin/sh
# demo.sh - a short guided tour of Phoenix for presentations.
# Run from the repository root after "make":   sh demo/demo.sh
# Set FAST=1 to run without pauses:            FAST=1 sh demo/demo.sh

P=./phoenix
[ -x "$P" ] || { echo "Build first: make"; exit 1; }
OUT=demo/out
mkdir -p "$OUT"

step() {
    printf '\n\033[1;33m== %s\033[0m\n' "$1"
    [ -n "$FAST" ] || { printf '(press Enter) '; read _; }
}

step "1/7  Classic Huffman, exactly like the exam answer"
$P explain "A11 B12 C13 D14 E24"

step "2/7  Compress a whole novel"
$P compress samples/alice29.txt -o $OUT/alice.phx -f

step "3/7  Why it beats classic Huffman: the entropy limits and where context helps"
$P explain samples/alice29.txt

step "4/7  It finds structure by itself: a bitmap image (RGB = every 3rd byte)"
$P compress samples/sky.bmp -o $OUT/sky.phx -f
$P info $OUT/sky.phx

step "5/7  Destroy 2000 bytes of the compressed novel"
$P damage $OUT/alice.phx -o $OUT/alice-damaged.phx --burst 2000 --seed 42 -f
$P test $OUT/alice-damaged.phx

step "6/7  ...and get the novel back, byte for byte"
$P decompress $OUT/alice-damaged.phx -o $OUT/alice-restored.txt -f
if cmp -s samples/alice29.txt $OUT/alice-restored.txt; then
    echo "Restored file is identical to the original."
fi

step "7/7  Bit-cost heatmap (green = cheap, red = expensive)"
$P heatmap samples/alice29.txt --bytes 700
$P heatmap samples/alice29.txt --html $OUT/heatmap.html
echo "Open $OUT/heatmap.html in a browser for the full page."
