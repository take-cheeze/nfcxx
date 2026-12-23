#!/usr/bin/env bash
# The instance cache of mrustc's callee-first inliner (docs/notes/mrustc-speed.md, "An incremental frontend"): a
# program's MIR dump is the same whether its library instances were optimised in this run or read from the cache.
# Each fixture is compiled with the cache off, then twice more in one pass over all of them with one cache file, so
# that a program finds the instances of the program before it (some of its own, some not) and then its own.
# Needs scripts/setup-mrustc.sh and scripts/setup-mrustc-session.sh (the snapshot compiler).
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
mrustc=$root/build/mrustc/src/bin/mrustc-snapshot
std=${MRUSTC_STD:-$root/build/mrustc/src/output-1.90.0}
[ -x "$mrustc" ] || { echo "run-instances: no snapshot compiler"; exit 1; }
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
compile() {  # compile SOURCE OUT.mir [VAR=VALUE...]
  local src=$1 out=$2
  shift 2
  env MRUSTC_TARGET_VER=1.90 "$@" "$mrustc" "$src" -o "$tmp/prog" -L "$std" --edition 2021 -C codegen-type=monomir -O \
    >"$tmp/log" 2>"$tmp/err" || return 1
  mv "$tmp/prog.mir" "$out"
}
pass=0; fail=0; cached=0
names=()
for src in "$root"/tests/mrustc/*.rs; do
  name=$(basename "$src" .rs)
  [ $# -eq 0 ] || [[ " $* " == *" $name "* ]] || continue
  if compile "$src" "$name.ref" NFCXX_MRUSTC_INSTANCES=0; then names+=("$name"); else echo "skip $name: it does not compile"; fi
done
for round in 1 2; do
  for name in "${names[@]}"; do
    src=$root/tests/mrustc/$name.rs
    for again in 1 2; do
      if ! compile "$src" "$name.mir" MRUSTC_INSTANCE_CACHE="$tmp/instances" MRUSTC_INSTANCE_STATS=1; then
        echo "FAIL $name: $(tail -2 "$tmp/log" | tr '\n' ' ')"; fail=$((fail + 1)); continue 2
      fi
      n=$(sed -n 's/.* cached=\([0-9]*\) .*/\1/p' "$tmp/err")
      cached=$((cached + ${n:-0}))
      if ! cmp -s "$name.mir" "$name.ref"; then
        echo "FAIL $name: the dump differs with the cache (round $round, build $again)"; fail=$((fail + 1)); continue 2
      fi
    done
    pass=$((pass + 1))
  done
done
echo "instances: pass $pass fail $fail, $cached cached instances used"
[ $fail -eq 0 ] && [ $cached -gt 0 ]
