#!/usr/bin/env bash
# nfcast-rb's compiled tier (lib/ast/rb, docs/notes/nfcast-rb.md). The interpreter alone runs the lowering suite
# (MRBBC_BACKEND=nfcast-rb tests/mrbbc/lower/run.sh); this checks the tier against it:
#   - each value program of tests/mrbbc/lower gives the same output and status interpreted (NFCAST_RB_TIER=off), compiled
#     before its start (NFCAST_RB_TIER=sync, which fills the cache), from the cache (no interpreted call at all), and mixed:
#     switched to the compiled functions after 1, 3 and 10 interpreted calls (NFCAST_RB_SO_AFTER), so that interpreted
#     frames run below compiled ones and the other way round;
#   - the background compile: a program that starts interpreted switches to compiled functions while it runs, and leaves
#     its entry in the cache;
#   - the cache: one entry per IR, a directory another user could write to is refused (the program runs interpreted).
# NFCAST_RB_ONLY=PATTERN runs only the lower programs whose name matches the shell pattern. Exit 77 (skip) without mrbc_rb
# (Prism; run under bundle exec), QBE or the mruby tool.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
MRBC=${MRBC:-$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb}
export MRBC_FALLBACK=${MRBC_FALLBACK:-/nonexistent}
QBE=${QBE:-$root/build/qbe/qbe}
if [ ! -x "$MRBC" ] || [ ! -x "$QBE" ] || [ ! -x "$root/build/mruby-tool/bin/mruby" ]; then
  echo "nfcast-rb: skipped (needs mrbc_rb, QBE at $QBE and the mruby tool)"
  exit 77
fi
export QBE
work=$(mktemp -d "${TMPDIR:-/tmp}/nfcast-rb.XXXXXX")
trap 'rm -rf "$work"' EXIT
src=$root/tools/mrbbc
c++ -std=c++17 -O1 -I"$src" -o "$work/lower" "$src/mrb_rite.cpp" "$src/mrb_lower.cpp" "$src/mrbbc_lower_main.cpp" || exit 1
X=$work/nfcast-rb
ruby "$root/scripts/nfcast-rb-build.rb" "$X" > /dev/null || exit 1
unset NFCAST_RB_TIER NFCAST_RB_TIER_AFTER NFCAST_RB_SO NFCAST_RB_SO_AFTER NFCAST_RB_VERBOSE NFCAST_RB_STATS NFCAST_RB_EMIT

lower() { # lower RB NAME: $work/NAME.ir
  "$MRBC" -o "$work/$2.rite" "$1" > /dev/null 2>&1 && "$work/lower" "$work/$2.rite" > "$work/$2.ir" 2> /dev/null
}

# one value program: every way of running it gives the interpreter's output and status
check_program() {
  local rb=$1 base out want ws got gs k so
  base=$(basename "$rb" .rb)
  out=$work/r_$base
  lower "$rb" "$base" || { echo "FAIL $base: lowering" > "$out"; return; }
  cd "$(dirname "$rb")" || return
  want=$(NFCAST_RB_TIER=off NFCAST_RB_PRINT_VALUE=1 "$X" "$work/$base.ir" 2>&1); ws=$?
  got=$(NFCAST_RB_CACHE=$work/cache_$base NFCAST_RB_TIER=sync NFCAST_RB_PRINT_VALUE=1 "$X" "$work/$base.ir" 2>&1); gs=$?
  if [ "$got" != "$want" ] || [ $gs != $ws ]; then echo "FAIL $base: sync compile gave [$got] ($gs), interpreted [$want] ($ws)" > "$out"; return; fi
  so=$(ls "$work/cache_$base"/*.so 2> /dev/null)
  [ -n "$so" ] || { echo "FAIL $base: sync compile left no cache entry" > "$out"; return; }
  got=$(NFCAST_RB_CACHE=$work/cache_$base NFCAST_RB_STATS=1 NFCAST_RB_PRINT_VALUE=1 "$X" "$work/$base.ir" 2> "$work/$base.stats"); gs=$?
  # the cached run: compiled from its start, so no module function is interpreted (stderr is the statistics line alone
  # unless the program writes to stderr)
  if ! grep -q '^nfcast-rb: 0 interpreted calls' "$work/$base.stats"; then
    echo "FAIL $base: the cached run interpreted: $(tail -n 1 "$work/$base.stats")" > "$out"; return
  fi
  got=$(NFCAST_RB_CACHE=$work/cache_$base NFCAST_RB_PRINT_VALUE=1 "$X" "$work/$base.ir" 2>&1); gs=$?
  if [ "$got" != "$want" ] || [ $gs != $ws ]; then echo "FAIL $base: the cached run gave [$got] ($gs), interpreted [$want] ($ws)" > "$out"; return; fi
  for k in 1 3 10; do
    got=$(NFCAST_RB_SO=$so NFCAST_RB_SO_AFTER=$k NFCAST_RB_PRINT_VALUE=1 "$X" "$work/$base.ir" 2>&1); gs=$?
    if [ "$got" != "$want" ] || [ $gs != $ws ]; then
      echo "FAIL $base: switched after $k calls gave [$got] ($gs), interpreted [$want] ($ws)" > "$out"; return
    fi
  done
  echo OK > "$out"
}

jobs=${NFCAST_RB_JOBS:-$(nproc 2> /dev/null || echo 4)}
n=0
for rb in "$root"/tests/mrbbc/lower/*.rb; do
  base=$(basename "$rb" .rb)
  [ -n "${NFCAST_RB_ONLY:-}" ] && case $base in $NFCAST_RB_ONLY) ;; *) continue ;; esac
  check_program "$rb" &
  n=$((n + 1))
  [ $((n % jobs)) -eq 0 ] && wait
done
wait
fail=0
ok=0
for r in "$work"/r_*; do
  [ -e "$r" ] || continue
  if [ "$(cat "$r")" = OK ]; then ok=$((ok + 1)); else cat "$r"; fail=1; fi
done

# the background compile: fib(33) runs long enough interpreted (about 11 million calls, a second or more) for the compile to
# finish first; fib(30) no longer did on CI once the interpreter got faster (0.3 s here)
cat > "$work/long.rb" << 'EOF'
def fib(n) = n < 2 ? n : fib(n - 1) + fib(n - 2)
puts fib(33)
EOF
lower "$work/long.rb" long || { echo "FAIL background: lowering"; fail=1; }
got=$(NFCAST_RB_CACHE=$work/cache_bg NFCAST_RB_TIER_AFTER=100 NFCAST_RB_VERBOSE=1 NFCAST_RB_STATS=1 "$X" "$work/long.ir" 2> "$work/bg.err")
if [ "$got" != 3524578 ] || ! grep -q '^nfcast-rb: compiling in the background' "$work/bg.err" ||
   ! grep -q '^nfcast-rb: running compiled' "$work/bg.err" || grep -q ' 0 compiled calls' "$work/bg.err"; then
  echo "FAIL background: output [$got], stderr:"; cat "$work/bg.err"; fail=1
fi
[ "$(ls "$work/cache_bg" | grep -c '\.so$')" = 1 ] || { echo "FAIL background: cache entries: $(ls -A "$work/cache_bg")"; fail=1; }
# the next run is compiled from the start; a second program has an entry of its own
NFCAST_RB_CACHE=$work/cache_bg NFCAST_RB_STATS=1 "$X" "$work/long.ir" > /dev/null 2> "$work/bg2.err"
grep -q '^nfcast-rb: 0 interpreted calls' "$work/bg2.err" || { echo "FAIL background: the second run: $(cat "$work/bg2.err")"; fail=1; }
printf 'puts 6 * 7\n' > "$work/other.rb"
lower "$work/other.rb" other && NFCAST_RB_CACHE=$work/cache_bg NFCAST_RB_TIER=sync "$X" "$work/other.ir" > /dev/null
[ "$(ls "$work/cache_bg" | grep -c '\.so$')" = 2 ] || { echo "FAIL cache: two programs, entries: $(ls -A "$work/cache_bg")"; fail=1; }
# no temporary file of a compile is left
[ -z "$(ls -A "$work/cache_bg" | grep -v '\.so$')" ] || { echo "FAIL cache: leftovers: $(ls -A "$work/cache_bg")"; fail=1; }

# a cache directory others can write to is refused: the program runs, interpreted, and nothing is compiled
mkdir -m 0777 "$work/open_cache"
chmod 0777 "$work/open_cache"
got=$(NFCAST_RB_CACHE=$work/open_cache NFCAST_RB_TIER=sync NFCAST_RB_VERBOSE=1 "$X" "$work/other.ir" 2> "$work/open.err")
if [ "$got" != 42 ] || ! grep -q 'unusable; interpreting only' "$work/open.err" || [ -n "$(ls -A "$work/open_cache")" ]; then
  echo "FAIL open cache: output [$got], stderr [$(cat "$work/open.err")], entries [$(ls -A "$work/open_cache")]"; fail=1
fi

if [ $fail -ne 0 ]; then
  echo "nfcast-rb: FAILED"
  exit 1
fi
echo "nfcast-rb: $ok programs agree interpreted, compiled, cached and mixed; the background switch and the cache checks pass"
