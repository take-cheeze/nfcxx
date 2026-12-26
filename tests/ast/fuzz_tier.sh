#!/usr/bin/env bash
# Differential fuzzing of the tier (docs/notes/ast.md, "Tiering") against a real Lua 5.4: random numeric kernels
# (fuzz/gen_kernel.rb, an mruby script run by scripts/mrb.rb; some of them assign upvalues of the chunk), called with random and
# sometimes wrongly typed arguments through
# pcall, and "segments": functions that are not kernels as a whole (they make a table), with locals of every type, one that a closure
# captures, a local function and random loops that read and assign them and sometimes return, which only the on-stack replacement of
# their loops compiles; run by the reference and by nfcast with every function and loop compiled at its first call or iteration; the
# output, error messages and the values of the chunk's upvalues and globals after each call included, must be equal. A mismatch is classified by
# running nfcast with the tier off: if that differs from the reference too, the engine and not the tier is at fault. Not part of CI
# (the programs in tests/ast/cases are; each seed compiles up to a few dozen functions, a few seconds each time on a cold cache).
#   tests/ast/fuzz_tier.sh [SEEDS [FUNCTIONS [FIRST_SEED]]]     (default: 30 seeds of 10 functions from seed 1)
#   LUA=/path/to/lua                 the reference (default: built from build/poly-lua/src like regen.sh does)
#   NFCXX_BACKEND=gcc|qbe            back end that builds the driver (default gcc)
#   NFCAST_TIER_CACHE=dir            the tier's cache (default: the library's)
#   FUZZ_MATH=1                      the kernels also call the math library functions the tier runs as operations (gen_kernel.rb)
#   NFCAST_TIER_JIT=pathb|il         the tier's route (docs/notes/ast.md, "Compiling"); with il the summary says how many units were
#                                    written as IL and how many were left to the other routes
#   FUZZ_JIT=1                       the driver runs with --jit, so the loops go to the machine-code tier first
#   FUZZ_TABLES=1                    functions whose loops append to tables, store into them and take their lengths (gen_kernel.rb)
#   FUZZ_STORES=1                    functions that store into the tables they are given, without `#`, so that the C tier compiles
#                                    them (docs/notes/ast.md, "Table stores in the C tier"); the tables are printed after each call
#   NFCAST_TIER_STORE_CKPT=n, NFCAST_TIER_STORE_LOG=n   (the engine's) the stores between two checkpoints and the size of the undo log
#   FUZZ_CTORS=1                     functions whose loops make tables and read and write their elements and fields (gen_kernel.rb)
#   NFCAST_GC_STRESS=1               (the engine's) a collection at every safe point, those of the machine code's loop edges too
cd "$(dirname "$0")/../.."
seeds=${1:-30}; nf=${2:-10}; first=${3:-1}
lua=${LUA:-}
if [ -z "$lua" ]; then
  [ -d build/poly-lua/src ] || { echo "fuzz_tier: no Lua source; run scripts/setup-poly-lua.sh, or pass LUA=/path/to/lua" >&2; exit 1; }
  mkdir -p build/ast-ref; lua=build/ast-ref/lua
  [ -x "$lua" ] || (cd build/poly-lua/src && cc -O2 -DLUA_USE_LINUX -o ../../ast-ref/lua $(ls l*.c | grep -v -E '^(luac|onelua|ltests)\.c$') -lm -ldl) || exit 1
fi
be=${NFCXX_BACKEND:-gcc}
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
NFCXX_BACKEND=$be ./nfcxx -O2 -I lib/ast tests/ast/driver.cpp lib/ast/nfcast_core.cpp lib/ast/nfcast_ops.cpp lib/ast/nfcast_parse.cpp \
  lib/ast/nfcast_nodes.cpp lib/ast/nfcast_lib.cpp lib/ast/nfcast_tier.cpp lib/ast/nfcast_jit.cpp lib/ast/nfcast_jitprof.cpp lib/ast/nfcast_bytecode.cpp tools/lua54bc/lua54_chunk.cpp -o "$tmp/driver" || exit 1
norm() { sed -E 's/0x[0-9a-f]{6,}/ADDR/g; s/-nan/nan/g' "$1"; }   # the sign of a NaN is not something the tier promises
export NFCXX="$PWD/nfcxx" NFCXX_BACKEND=$be
bad=0; compiled=0; calls=0; osr=0; il=0; ilfb=0
for seed in $(seq "$first" $((first + seeds - 1))); do
  scripts/mrb.rb tests/ast/fuzz/gen_kernel.rb "$seed" "$nf" > "$tmp/p.lua"
  timeout 20 "$lua" "$tmp/p.lua" > "$tmp/ref.raw" 2>&1 || { echo "skip seed $seed: the reference takes too long"; continue; }
  norm "$tmp/ref.raw" > "$tmp/ref.out"
  NFCAST_TIER=sync NFCAST_TIER_THRESHOLD=1 timeout 300 "$tmp/driver" ${FUZZ_JIT:+--jit} --stats "$tmp/p.lua" > "$tmp/tier.raw" 2> "$tmp/tier.err"; norm "$tmp/tier.raw" > "$tmp/tier.out"
  st=$(grep '^tier:' "$tmp/tier.err")
  c=$(sed -E 's/.*compiled=([0-9]+).*/\1/' <<<"$st"); k=$(sed -E 's/.* calls=([0-9]+).*/\1/' <<<"$st")
  compiled=$((compiled + ${c:-0})); calls=$((calls + ${k:-0}))
  i=$(grep '^tier-il:' "$tmp/tier.err"); il=$((il + $(sed -n -E 's/.* il_units=([0-9]+).*/\1/p' <<<"$i" | grep . || echo 0)))
  ilfb=$((ilfb + $(sed -n -E 's/.* il_fallbacks=([0-9]+).*/\1/p' <<<"$i" | grep . || echo 0)))
  o=$(grep '^tier-osr:' "$tmp/tier.err" | sed -E 's/.* runs=([0-9]+).*/\1/'); osr=$((osr + ${o:-0}))
  if ! cmp -s "$tmp/ref.out" "$tmp/tier.out"; then
    NFCAST_TIER=0 timeout 60 "$tmp/driver" "$tmp/p.lua" > "$tmp/off.raw" 2>&1; norm "$tmp/off.raw" > "$tmp/off.out"
    if cmp -s "$tmp/ref.out" "$tmp/off.out"; then who="TIER"; else who="engine (also without the tier)"; fi
    bad=$((bad + 1)); echo "MISMATCH seed $seed: $who"; diff "$tmp/ref.out" "$tmp/tier.out" | head -6
    cp "$tmp/p.lua" "/tmp/nfcast-tier-fuzz-fail-$seed.lua"; echo "  program kept as /tmp/nfcast-tier-fuzz-fail-$seed.lua"
  fi
done
[ $bad = 0 ] && echo "ok   tier fuzz: $seeds seeds of $nf functions on $be, no mismatch ($compiled functions and loops compiled, $calls calls ran as native code, $osr loops taken over by native code${NFCAST_TIER_JIT:+; route $NFCAST_TIER_JIT}$([ $((il + ilfb)) -gt 0 ] && echo ", $il units written as IL and $ilfb left to the other routes"))" || echo "FAIL tier fuzz: $bad program(s) differ"
exit $((bad != 0))
