#!/usr/bin/env bash
# The assembly cache over every fixture: each program is built with no cache, then with a cache (which stores the
# entries), then once more after the whole-program entries are removed, so that every function with an entry is
# restored instead of lowered, and a last time with every other entry removed as well, so that lowered and restored
# functions call each other. The four programs print the same. Needs scripts/setup-mrustc.sh.
# See docs/notes/mrustc-speed.md ("The assembly cache").
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
driver=$root/scripts/mrustc-monomir.sh
unset NFCXX_CACHE NFCXX_CACHE_LOG MRUSTC_NFCC_KEEP MRUSTC_MONOMIR_OWN NFCXX_NO_ASM_CACHE
export NFCXX_PATHB_SSA_BUILD_BACKEND=ruby
pass=0; fail=0; restored=0
for src in "$root"/tests/mrustc/*.rs; do
  name=$(basename "$src" .rs)
  case $name in
    # (their output is the time, or an address)
    speed|time|dlopen|shared_load) continue ;;
  esac
  [ $# -eq 0 ] || [[ " $* " == *" $name "* ]] || continue
  if ! "$driver" "$src" -o "$name.ref" >"$name.log" 2>&1; then
    echo "skip $name: it does not build without a cache"; continue
  fi
  want=$("./$name.ref" 2>&1 </dev/null); want_rc=$?
  ok=1
  for round in store restore mixed; do
    : >cache.log
    if ! "$driver" --cache="$name.cache" --cache-log=cache.log "$src" -o "$name.$round" >>"$name.log" 2>&1; then
      echo "FAIL $name: $round build: $(tail -2 "$name.log" | tr '\n' ' ')"; ok=0; break
    fi
    got=$("./$name.$round" 2>&1 </dev/null); rc=$?
    if [ "$rc" != "$want_rc" ] || [ "$got" != "$want" ]; then
      echo "FAIL $name: $round build prints '$(printf %s "$got" | head -c 200)', exit $rc"; ok=0; break
    fi
    if grep -q 'compiling again without the assembly cache' "$name.log"; then
      echo "FAIL $name: $round build fell back"; ok=0; break
    fi
    if [ $round != store ]; then
      n=$(sed -n 's/^mrustc-asm-emit restored=\([0-9]*\) .*/\1/p' cache.log)
      restored=$((restored + ${n:-0}))
    fi
    # (the whole-program entries: the object by the source's key, by its MIR, and the linked program)
    find "$name.cache/mrustc" -mindepth 1 -maxdepth 1 \( -name mir -o -name linked -o -regex '.*/[0-9a-f]+' \) -exec rm -rf {} +
    if [ $round = restore ]; then
      i=0
      for entry in "$name.cache"/mrustc/asm/*/*; do
        case $entry in */ok) continue ;; esac
        i=$((i + 1)); [ $((i % 2)) = 0 ] || rm -f "$entry"
      done
    fi
  done
  if [ $ok = 1 ]; then pass=$((pass + 1)); else fail=$((fail + 1)); fi
  rm -rf "$name.cache" "$name.ref" "$name.store" "$name.restore" "$name.mixed"
done
echo "asm cache: pass $pass fail $fail, $restored functions restored"
[ $fail -eq 0 ] && [ $restored -gt 0 ]
