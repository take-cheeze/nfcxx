#!/usr/bin/env bash
# The code cache of tools/pathb-jit (docs/notes/pathb-jit.md, "Code cache"; tests/pathb-jit/run.sh runs each test of the IL from it):
#   - a damaged or cut file is not used, and is written again;
#   - the bound: programs fill a directory well past PATHB_JIT_CACHE_MAX. After every run its files are within it, a program used between them
#     (its file made two hours old first) stays, what is not the cache's is left alone, an old temporary file goes and a fresh one stays;
#   - pathb-jit --cache-trim DIR, and PATHB_JIT_CACHE_MAX=0, which keeps everything.
#   tests/pathb-jit/cache.sh      PATHB_JIT_ARCH: tests/pathb-jit/arch.sh
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/pathb-jit/arch.sh"
c=$tmp/c n=20 hot=100 pass=0 fail=0   # n programs, and the one used between them
mkdir "$c"
gen() {   # gen K: a program that returns K
  local j
  for j in 0 1 2 3 4 5; do
    printf 'function w $f%d(w %%a) {\n@start\n\t%%n =w and %%a, 15\n\t%%s =w copy %d\n@loop\n\t%%i =w phi @start 0, @loop %%i1\n' "$j" $(($1 * 7 + j))
    printf '\t%%t =w mul %%s, %%n\n\t%%s =w add %%t, %d\n\t%%s =w xor %%s, %%i\n\t%%i1 =w add %%i, 1\n\t%%c =w csltw %%i1, %%n\n' $(($1 + j))
    printf '\tjnz %%c, @loop, @end\n@end\n\tret %%s\n}\n'
  done
  printf 'export function w $main() {\n@start\n\t%%x =w copy 3\n'
  for j in 0 1 2 3 4 5; do printf '\t%%x =w call $f%d(w %%x)\n' "$j"; done
  printf '\t%%z =w and %%x, 0\n\t%%r =w add %%z, %d\n\tret %%r\n}\n' "$1"
}
for k in $(seq 1 $n) $hot; do gen "$k" > "$tmp/p$k.ssa"; done
ok() { pass=$((pass+1)); }
bad() { fail=$((fail+1)); echo "FAIL $*"; }
files() { find "$c" -maxdepth 1 -type f | LC_ALL=C grep -E '/[0-9a-f]{32}\.pjc$'; }   # (without what GNU has only)
bytes() { wc -c < "$1" | tr -d ' '; }
total() { local s=0 x; while read -r x; do s=$((s + $(bytes "$x"))); done < <(files); echo $s; }
count() { files | wc -l | tr -d ' '; }
age() { perl -e '$t = time - 3600 * shift; utime $t, $t, @ARGV' "$@"; }   # age HOURS FILE...
cut_to() { perl -e 'truncate $ARGV[1], $ARGV[0]' "$@"; }
go() {   # go K hit|miss: runs program K with the cache
  local rc got=miss
  ${jitexec[@]+"${jitexec[@]}"} "$jit/pathb-jit" --time --cache "$c" "$tmp/p$1.ssa" 2> "$tmp/err"
  rc=$?
  grep -q 'functions from the cache' "$tmp/err" && got=hit
  if [ $rc = "$1" ] && [ $got = "$2" ]; then ok; else bad "p$1 returned $rc, a $got: $(head -1 "$tmp/err")"; fi
}

# damage
go $hot miss
f=$(files)
[ -f "$f" ] || { echo "FAIL no cache file"; exit 1; }
size=$(bytes "$f")
for at in 0 20 $((size / 3)) $((size / 2)) $((size - 1)); do
  printf '\125\252\125' | dd of="$f" bs=1 seek="$at" conv=notrunc status=none
  go $hot miss
  go $hot hit
done
for at in 0 10 $((size / 2)) $((size - 1)); do
  cut_to "$at" "$f"
  go $hot miss
  go $hot hit
done

# not the cache's: a file larger than the bound, a name that is nearly one of its, a directory with such a name; and two temporary files
yes note | head -c 1000000 > "$c/notes.txt"
echo x > "$c/0123456789abcdef0123456789abcdef.pjc.bak"
echo x > "$c/0123456789ABCDEF0123456789ABCDEF.pjc"
mkdir "$c/00000000000000000000000000000000.pjc"
echo x > "$c/fedcba9876543210fedcba9876543210.pjc.Ab12cD"
age 48 "$c/fedcba9876543210fedcba9876543210.pjc.Ab12cD"
echo x > "$c/fedcba9876543210fedcba9876543210.pjc.eF34gH"
sums() { (cd "$c" && cksum notes.txt 0123456789abcdef0123456789abcdef.pjc.bak 0123456789ABCDEF0123456789ABCDEF.pjc); }
others=$(sums)
max=$((5 * size))
export PATHB_JIT_CACHE_MAX=$max
for k in $(seq 1 $n); do
  files | tr '\n' '\0' | xargs -0 perl -e '$t = time - 7200; utime $t, $t, @ARGV'
  go $hot hit
  go "$k" miss
  t=$(total)
  [ "$t" -le "$max" ] && ok || bad "after p$k the files take $t bytes, over $max"
  [ -f "$f" ] && ok || bad "after p$k the program used in between is gone"
done
[ "$(count)" -lt $((n + 1)) ] && ok || bad "nothing was trimmed"
go "$n" hit
[ -e "$c/fedcba9876543210fedcba9876543210.pjc.Ab12cD" ] && bad "an old temporary file stays" || ok
[ "$others" = "$(sums)" ] && [ -d "$c/00000000000000000000000000000000.pjc" ] && [ -f "$c/fedcba9876543210fedcba9876543210.pjc.eF34gH" ] \
  && ok || bad "a file that is not the cache's was changed"

PATHB_JIT_CACHE_MAX=1 ${jitexec[@]+"${jitexec[@]}"} "$jit/pathb-jit" --cache-trim "$c" && [ "$(count)" -eq 0 ] && [ "$others" = "$(sums)" ] && ok || bad "--cache-trim left $(count) files"
${jitexec[@]+"${jitexec[@]}"} "$jit/pathb-jit" --cache-trim "$tmp/none" 2> /dev/null && bad "--cache-trim of a missing directory" || ok
export PATHB_JIT_CACHE_MAX=0
for k in $(seq 1 $n); do go "$k" miss; done
[ "$(count)" -eq "$n" ] && ok || bad "PATHB_JIT_CACHE_MAX=0 kept $(count) of $n files"
echo "pathb-jit cache: $pass passed, $fail failed"
[ $fail = 0 ]
