#!/usr/bin/env bash
# qbemir's code cache (qbemir-run --cache DIR; docs/notes/qbe-mir.md): each of QBE's tests (3rd/qbe/test/*.ssa, with
# its C driver; and tests/qbe-mir/il/*.ssa) runs once to fill an empty cache and again from it. The second run must
# load the whole image (no unit parsed, no function compiled), and print and return what the first did. Then the
# image section alone is damaged: the third run must take the partial path (the units parsed, MIR's functions from
# the cache, none compiled; sljit's are compiled again) and give the same. Then the files are corrupted in the middle
# and the run must still give the same (a file or section that does not read is not used).
#   tests/qbe-mir/cache.sh [TEST.ssa...]      build first: scripts/setup-qbe-mir.sh
#   QBE_MIR_FLAGS="-O0 --eager" tests/qbe-mir/cache.sh   other qbemir-run options
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/qbe-mir/arch.sh"
run=(${qmexec[@]+"${qmexec[@]}"} "$qmdir/qbemir-run")
[ -x "$qmdir/qbemir-run" ] || { echo "qbe-mir cache: ${qmdir#$root/}/qbemir-run is not built (scripts/setup-qbe-mir.sh)" >&2; exit 2; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

extract() {
  awk "/^# >>> $1/ { p = 1; next } /^# <<</ { p = 0 } p" "$2" | sed -e 's/# //' -e 's/#$//'
}

skip=$(awk '!/^#/ {print $1}' "$qmexp")   # refused, or a driver c2mir gets wrong
if [ $# -gt 0 ]; then tests=("$@"); else tests=("$root"/3rd/qbe/test/[!_]*.ssa "$root"/tests/qbe-mir/il/*.ssa); fi
pass=0 fail=0 loaded=0 partial=0
# damage the image section (type 2) of a cache file: a byte of its body. The file: the magic (20 bytes), the key
# (16), the number of sections (u32); each section: type u32, length u64, checksum u64, then the body.
noimage='
import struct, sys
f = open(sys.argv[1], "r+b"); b = bytearray(f.read())
p = 20 + 16; ns, = struct.unpack_from("<I", b, p); p += 4
for _ in range(ns):
    ty, n, _s = struct.unpack_from("<IQQ", b, p); p += 20
    if ty == 2 and n: b[p + n // 2] ^= 0x55
    p += n
f.seek(0); f.write(b)'
command -v python3 >/dev/null || { echo "qbe-mir cache: python3 is needed" >&2; exit 2; }
for t in "${tests[@]}"; do
  n=$(basename "$t")
  qmskip "$t" && continue
  grep -qx "$n" <<<"$skip" && continue
  extract driver "$t" > "$tmp/drv.c"
  args=()
  [ -s "$tmp/drv.c" ] && args=(--driver "$tmp/drv.c")
  rm -rf "$tmp/c"; mkdir "$tmp/c"
  # shellcheck disable=SC2086
  go() { "${run[@]}" ${QBE_MIR_FLAGS:-} --time --cache "$tmp/c" "$t" ${args[@]+"${args[@]}"} -- a b c > "$tmp/out$1" 2> "$tmp/err$1"
         echo "$?" >> "$tmp/out$1"; }
  go 1; go 2
  for f in "$tmp"/c/*.qmc; do [ -f "$f" ] && python3 -c "$noimage" "$f"; done
  go 3
  for f in "$tmp"/c/*.qmc; do [ -f "$f" ] && printf 'garbage' | dd of="$f" bs=1 seek=$(( $(qmsize "$f") / 2 )) conv=notrunc 2>/dev/null; done
  go 4
  stat=$(grep -o '[0-9]* functions from the cache, [0-9]* compiled, [0-9]* units parsed.*' "$tmp/err2")
  stat3=$(grep -o '[0-9]* functions from the cache, [0-9]* compiled, [0-9]* units parsed.*' "$tmp/err3")
  if ! cmp -s "$tmp/out1" "$tmp/out2" || ! cmp -s "$tmp/out1" "$tmp/out3" || ! cmp -s "$tmp/out1" "$tmp/out4"; then
    fail=$((fail+1)); echo "FAIL $n: the runs differ"
    for i in 2 3 4; do diff "$tmp/out1" "$tmp/out$i" | head -5; done
  elif ! grep -q '^[1-9][0-9]* functions from the cache, 0 compiled, 0 units parsed (the whole image)\( (tiered code from the cache)\)\?$' <<<"$stat"; then
    fail=$((fail+1)); echo "FAIL $n: the second run: ${stat:-no cache statistics}"; head -3 "$tmp/err2"
  elif grep -q 'whole image' <<<"$stat3" || ! grep -q '^[0-9]* functions from the cache, 0 compiled, [1-9][0-9]* units parsed\( (tiered code from the cache)\)\?$' <<<"$stat3"; then
    fail=$((fail+1)); echo "FAIL $n: the third run (no image): ${stat3:-no cache statistics}"; head -3 "$tmp/err3"
  else
    pass=$((pass+1)); loaded=$((loaded+${stat%% *})); partial=$((partial+${stat3%% *}))
  fi
done
echo "qbe-mir cache: $pass passed ($loaded functions from the whole image, $partial on the partial path), $fail failed"
[ "$fail" -eq 0 ]
