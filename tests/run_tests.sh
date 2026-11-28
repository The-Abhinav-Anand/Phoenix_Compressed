#!/bin/sh
# run_tests.sh - end-to-end tests of the phoenix command line.
# Usage: sh tests/run_tests.sh [path/to/phoenix]      (make test runs it)
# Needs only a POSIX shell; test data comes from tests/tools.

PHX=${1:-./phoenix}
T=tests/tmp
TOOLS=tests/tools
CC=${CC:-cc}
mkdir -p "$T"
[ -x "$TOOLS" ] || [ -x "$TOOLS.exe" ] || $CC -O2 -o "$TOOLS" tests/tools.c || exit 1

pass=0
fail=0
ok()  { pass=$((pass + 1)); }
bad() { fail=$((fail + 1)); echo "FAIL: $*"; }
same() { $TOOLS same "$1" "$2"; }
expect_code() { # expect_code CODE description command...
    want=$1; what=$2; shift 2
    "$@" >/dev/null 2>&1
    got=$?
    if [ "$got" = "$want" ]; then ok; else bad "$what (exit $got, expected $want)"; fi
}

echo "== round trips (10 kinds of data x 11 sizes x 3 modes)"
for kind in text random zeros onebyte twosym skewed rgb wav records binary; do
    for size in 0 1 2 255 4095 4096 4097 262143 262144 262145 700000; do
        f=$T/$kind-$size
        $TOOLS gen $kind $size 7 "$f" || { bad "gen $kind $size"; continue; }
        for mode in --smart --classic --max; do
            [ "$mode" = "--max" ] && [ $size -gt 300000 ] && continue
            if $PHX compress "$f" -o "$f.phx" -f -q $mode &&
               $PHX test "$f.phx" -q &&
               $PHX decompress "$f.phx" -o "$f.out" -f -q &&
               same "$f" "$f.out"; then ok; else bad "round trip $kind $size $mode"; fi
        done
        rm -f "$f.phx" "$f.out"
    done
done

echo "== block sizes and recovery levels"
$TOOLS gen text 1500000 3 $T/big
for opt in "-b 4" "-b 64" "-b 1024" "-b 16384" "-r 0" "-r 1" "-r 20" "-r 50"; do
    if $PHX compress $T/big -o $T/big.phx -f -q $opt && $PHX decompress $T/big.phx -o $T/big.out -f -q &&
       same $T/big $T/big.out; then ok; else bad "options $opt"; fi
done

echo "== default file names and overwrite protection"
cp $T/text-4097 $T/name.txt
rm -f $T/name.txt.phx
expect_code 0 "compress with default name" $PHX compress $T/name.txt -q
[ -f $T/name.txt.phx ] && ok || bad "default .phx name"
expect_code 1 "refuse to overwrite the original" $PHX decompress $T/name.txt.phx -q
expect_code 0 "overwrite with -f" $PHX decompress $T/name.txt.phx -q -f
same $T/text-4097 $T/name.txt && ok || bad "restored by default name"
cp $T/name.txt.phx $T/renamed.bin
rm -f $T/name.txt
expect_code 0 "restore stored name" $PHX decompress $T/renamed.bin -q
same $T/text-4097 $T/name.txt && ok || bad "stored original name used"

echo "== self-healing through the command line"
$TOOLS gen text 400000 11 $T/heal
$PHX compress $T/heal -o $T/heal.phx -f -q
for d in "--burst 300" "--burst 2000" "--flips 1" "--flips 7" "--bytes 3" "--burst 100 --flips 3"; do
    for seed in 1 2 3; do
        $PHX damage $T/heal.phx -o $T/heal-bad.phx -f -q --seed $seed $d
        if $PHX decompress $T/heal-bad.phx -o $T/heal.out -f -q && same $T/heal $T/heal.out; then ok
        else bad "heal after damage $d seed $seed"; fi
    done
done
$PHX damage $T/heal.phx -o $T/heal-bad.phx -f -q --seed 5 --burst 3000
expect_code 0 "repair in place" $PHX repair $T/heal-bad.phx -q
expect_code 0 "repaired file tests OK" $PHX test $T/heal-bad.phx -q
$PHX decompress $T/heal-bad.phx -o $T/heal.out -f -q && same $T/heal $T/heal.out && ok || bad "repaired file content"
# far too much damage: partial recovery, exit code 2, same length
$PHX compress $T/heal -o $T/heal0.phx -f -q -r 0 -b 16
$PHX damage $T/heal0.phx -o $T/heal-bad.phx -f -q --seed 9 --burst 40000
expect_code 2 "heavy damage gives exit code 2" $PHX decompress $T/heal-bad.phx -o $T/heal.out -f -q
expect_code 2 "test reports heavy damage" $PHX test $T/heal-bad.phx -q
expect_code 2 "repair refuses unrecoverable damage" $PHX repair $T/heal-bad.phx -o $T/heal-fixed.phx -f -q

echo "== errors are reported with the right exit codes"
expect_code 1 "missing input" $PHX compress $T/does-not-exist -q
expect_code 3 "not a phoenix file" $PHX decompress $T/text-4097 -o $T/x.out -f -q
expect_code 1 "unknown command" $PHX frobnicate
expect_code 1 "unknown option" $PHX compress $T/text-4097 --bogus
expect_code 1 "bad block size" $PHX compress $T/text-4097 -b 100 -f
expect_code 1 "bad recovery value" $PHX compress $T/text-4097 -r 99 -f
expect_code 1 "same input and output" $PHX compress $T/text-4097 -o $T/text-4097 -f

echo "== explain, heatmap, bench, info"
expect_code 0 "explain frequencies" $PHX explain "A11 B12 C13 D14 E24"
expect_code 0 "explain with colons" $PHX explain --freq "a:30, b:25, c:20, d:10, e:15"
expect_code 0 "explain one symbol" $PHX explain --freq "Z:5"
expect_code 0 "explain text" $PHX explain --text "ABRACADABRA"
expect_code 1 "explain rejects bad input" $PHX explain --freq "A B C"
expect_code 0 "explain a file" $PHX explain $T/text-262145
expect_code 0 "explain an empty file" $PHX explain $T/text-0
expect_code 0 "heatmap" $PHX heatmap $T/text-4097 --no-color
expect_code 0 "heatmap html" $PHX heatmap $T/text-262145 --html $T/heat.html
expect_code 0 "bench" $PHX bench $T/text-4097 $T/rgb-262145
expect_code 0 "info" $PHX info $T/heal.phx -v
expect_code 0 "help" $PHX help
$PHX explain "A11 B12 C13 D14 E24" --no-color | grep -q "171 bits" && ok || bad "exam answer 171 bits"
$PHX explain --freq "a:30 b:25 c:20 d:10 e:15" --no-color | grep -q "225 bits" && ok || bad "exam answer 225 bits"

echo "== interactive menu"
printf '5\nA11 B12 C13\n\n0\n' | $PHX >/dev/null 2>&1 && ok || bad "menu explain"
printf '1\n%s\n%s\n\n\n2\n%s\n%s\n\n0\n' $T/text-4097 $T/menu.phx $T/menu.phx $T/menu.out | $PHX >/dev/null 2>&1
same $T/text-4097 $T/menu.out && ok || bad "menu compress + decompress"

echo
echo "passed: $pass   failed: $fail"
[ $fail -eq 0 ] && rm -rf "$T"
[ $fail -eq 0 ]
