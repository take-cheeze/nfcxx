#!/usr/bin/env bash
# qbemir's code cache bound (QBEMIR_CACHE_MAX; docs/notes/qbe-mir.md, "Code cache"): distinct programs fill one cache
# directory well past a small bound. After every run the cache files must stay within it, a program used between them
# (its file aged two hours first, so that the hit refreshes its mtime) must survive and keep loading from the cache,
# every run must return what it should, files that are not the cache's must be left alone, a day-old temporary file
# must go and a fresh one stay. Then qbemir-run --cache-trim DIR trims to a bound given, and QBEMIR_CACHE_MAX=0 keeps
# everything.
#   tests/qbe-mir/cache-trim.sh                    build first: scripts/setup-qbe-mir.sh
#   QBE_MIR_FLAGS="--eager -O3" tests/qbe-mir/cache-trim.sh   other qbemir-run options
#   QBEMIR_ARCH=aarch64 tests/qbe-mir/cache-trim.sh    another target's build, under qemu (tests/qbe-mir/arch.sh)
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
. "$root/tests/qbe-mir/arch.sh"
run=$qmdir/qbemir-run
[ -x "$run" ] || { echo "qbe-mir cache-trim: ${qmdir#$root/}/qbemir-run is not built (scripts/setup-qbe-mir.sh)" >&2; exit 2; }
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
c=$tmp/c
mkdir "$c"
n=20     # programs
hot=100  # the one used between them

# gen K: IL whose main returns K, with a few functions so that its code is not tiny
gen() {
  local k=$1 j
  for j in 0 1 2 3 4 5; do
    cat <<IL
function w \$f$j(w %a) {
@start
	%n =w and %a, 15
	%s =w copy $((k * 7 + j))
	%i =w copy 0
@loop
	%t =w mul %s, %n
	%s =w add %t, $((k + j))
	%s =w xor %s, %i
	%i =w add %i, 1
	%c =w csltw %i, %n
	jnz %c, @loop, @end
@end
	ret %s
}
IL
  done
  cat <<IL
export function w \$main() {
@start
	%x =w call \$f0(w 3)
	%x =w call \$f1(w %x)
	%x =w call \$f2(w %x)
	%x =w call \$f3(w %x)
	%x =w call \$f4(w %x)
	%x =w call \$f5(w %x)
	%z =w and %x, 0
	%r =w add %z, $k
	ret %r
}
IL
}
for k in $(seq 1 $n) $hot; do gen "$k" > "$tmp/p$k.ssa"; done

pass=0 fail=0
ok() { pass=$((pass+1)); }
bad() { fail=$((fail+1)); echo "FAIL $*"; }
# the cache's files (the names qbemir writes), and their bytes
files() { local f; for f in $(cd "$c" && ls | LC_ALL=C grep -E '^[0-9a-f]{32}\.qmc$'); do [ -f "$c/$f" ] && echo "$c/$f"; done; }
total() { local s=0 f; for f in $(files); do s=$((s + $(stat -c %s "$f"))); done; echo "$s"; }
count() { files | wc -l; }
# go K WHAT: run program K with the cache; it must return K; WHAT (hit or miss) is what its statistics must say
go() {
  local k=$1 rc st
  # shellcheck disable=SC2086
  "${qmemu[@]}" "$run" ${QBE_MIR_FLAGS:-} --time --cache "$c" "$tmp/p$k.ssa" > /dev/null 2> "$tmp/err"
  rc=$?
  st=$(grep -o '[0-9]* functions from the cache, [0-9]* compiled' "$tmp/err")
  if [ "$rc" -ne "$k" ]; then bad "p$k returned $rc"; head -3 "$tmp/err"; return; fi
  case $2 in
    hit) grep -q '^[1-9][0-9]* functions from the cache, 0 compiled$' <<<"$st" || { bad "p$k: not from the cache: $st"; return; } ;;
    miss) grep -q '^0 functions from the cache, [1-9][0-9]* compiled$' <<<"$st" || { bad "p$k: $st"; return; } ;;
  esac
  ok
}

# what is not the cache's: a note larger than the bound (if it counted, the cache could keep nothing), a near-miss
# name, a directory with a cache file's name, and two temporary files, a day old (a writer that died) and fresh
yes note | head -c 65536 > "$c/notes.txt"
printf x > "$c/0123456789abcdef0123456789abcdef.qmc.bak"
printf x > "$c/0123456789ABCDEF0123456789ABCDEF.qmc"
mkdir "$c/00000000000000000000000000000000.qmc"
printf x > "$c/fedcba9876543210fedcba9876543210.qmc.99999.tmp"
touch -d '2 days ago' "$c/fedcba9876543210fedcba9876543210.qmc.99999.tmp"
printf x > "$c/fedcba9876543210fedcba9876543210.qmc.99998.tmp"
others=$(cd "$c" && md5sum notes.txt 0123456789abcdef0123456789abcdef.qmc.bak 0123456789ABCDEF0123456789ABCDEF.qmc)

# the bound: about five programs' files
QBEMIR_CACHE_MAX=0 go $hot miss
hotf=$(files)
[ -f "$hotf" ] || { echo "qbe-mir cache-trim: no cache file written"; exit 1; }
max=$(( 5 * $(stat -c %s "$hotf") ))
export QBEMIR_CACHE_MAX=$max
[ -e "$c/fedcba9876543210fedcba9876543210.qmc.99999.tmp" ] && bad "a day-old temporary file was kept" || ok

for k in $(seq 1 $n); do
  touch -d '2 hours ago' $(files)   # as if two hours had passed: the next hit refreshes the file
  go $hot hit
  go "$k" miss
  t=$(total)
  [ "$t" -le "$max" ] && ok || bad "after p$k the cache files take $t bytes, over $max"
  [ -f "$hotf" ] && ok || bad "after p$k the file of the program used in between is gone"
done
m=$(count)
[ "$m" -lt $((n + 1)) ] && ok || bad "nothing was trimmed ($m files)"
go "$n" hit   # the newest stays
[ "$others" = "$(cd "$c" && md5sum notes.txt 0123456789abcdef0123456789abcdef.qmc.bak 0123456789ABCDEF0123456789ABCDEF.qmc)" ] \
  && [ -d "$c/00000000000000000000000000000000.qmc" ] && [ -f "$c/fedcba9876543210fedcba9876543210.qmc.99998.tmp" ] \
  && ok || bad "a file that is not the cache's was changed or deleted"

# explicit trimming, to one byte: every cache file goes (the fresh temporary file still counts, and stays)
QBEMIR_CACHE_MAX=1 "${qmemu[@]}" "$run" --cache-trim "$c" && ok || bad "--cache-trim failed"
[ "$(count)" -eq 0 ] && [ -f "$c/0123456789ABCDEF0123456789ABCDEF.qmc" ] && ok \
  || bad "--cache-trim to one byte left $(count) files"
"${qmemu[@]}" "$run" --cache-trim "$tmp/none" 2> /dev/null && bad "--cache-trim of a missing directory succeeded" || ok

# no bound: nothing goes
export QBEMIR_CACHE_MAX=0
for k in $(seq 1 $n); do go "$k" miss; done
[ "$(count)" -eq "$n" ] && ok || bad "QBEMIR_CACHE_MAX=0 kept $(count) of $n files"

echo "qbe-mir cache-trim: $pass passed, $fail failed (bound $max bytes)"
[ "$fail" -eq 0 ]
