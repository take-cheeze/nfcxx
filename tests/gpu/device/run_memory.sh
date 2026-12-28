#!/usr/bin/env bash
# Device memory checks: a pointer read checked for null (nonnull.cpp: a valid pointer gives the right results, a null
# pointer traps the kernel) and block-shared memory with a barrier (shared.cpp: a block-level reversal through a
# file-scope static array, which the emitter lowers to .shared, with __nfcxx_syncthreads as bar.sync 0).
# Needs the Path B harness, ptxas, cuda_runtime.h, libcudart and an NVIDIA GPU; skips (exit 0) when one is missing.
set -euo pipefail
cd "$(dirname "$0")"
root=$(cd ../../.. && pwd)
[ -x "$root/build/pathb-ptx-emit" ] || ninja -C "$root/tools/pathb-ptx-emit" >/dev/null || exit 1
cuda=${CUDA_HOME:-/usr/local/cuda}
if [ ! -x "${PATHB_CPFE:-$root/build/pathb/cmake/bin/cpfe}" ] || [ ! -x "$cuda/bin/ptxas" ] || [ ! -f "$cuda/include/cuda_runtime.h" ] \
   || [ ! -e "$cuda/lib64/libcudart.so" ] || ! command -v nvidia-smi >/dev/null; then
  echo "SKIP: gpu memory: needs the Path B harness, ptxas, cuda_runtime.h, libcudart and nvidia-smi"; exit 0
fi

fail=0
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
export LD_LIBRARY_PATH="$cuda/lib64:/usr/lib/x86_64-linux-gnu"
lower() { # lower SRC.cpp OUT: front end, emitter, ptxas; OUT.ptx and OUT.cubin
  "$root/scripts/pathb-dump.rb" --ir --freestanding "$1" > "$2.ir" \
    && "$root/build/pathb-ptx-emit" --emit "$2.ir" > "$2.ptx" \
    && "$cuda/bin/ptxas" -arch=sm_75 "$2.ptx" -o "$2.cubin"
}

gcc -O2 -Wall -I"$cuda/include" -L"$cuda/lib64" launch_nonnull.c -o "$out/launch_nonnull" -lcudart
gcc -O2 -Wall -I"$cuda/include" -L"$cuda/lib64" launch_shared.c -o "$out/launch_shared" -lcudart

# 1. nonnull: the golden IR has the check; the valid pointer gives 0 mismatches; the null pointer traps.
lower nonnull.cpp "$out/nonnull"
if diff -u nonnull.ir "$out/nonnull.ir" >/dev/null && grep -q "setp.eq.u64.*, 0;" "$out/nonnull.ptx" && grep -q "@%p0 trap;" "$out/nonnull.ptx"; then
  echo "nonnull lowering: ok"
else
  echo "nonnull lowering: FAIL"; fail=1
fi
k=_Z13load_plus_onePKiPi
if "$out/launch_nonnull" "$out/nonnull.cubin" $k ok; then echo "run nonnull ok: ok"; else echo "run nonnull ok: FAIL"; fail=1; fi
if "$out/launch_nonnull" "$out/nonnull.cubin" $k null; then echo "run nonnull null: ok"; else echo "run nonnull null: FAIL"; fail=1; fi

# 1b. merged checks (pathb-ptx-emit --check-merge, on by default): the four checks of checks_merge.ir's loads and store
# share one trap, after the last load and before the store; with --check-merge=off each check keeps its own trap.
"$root/build/pathb-ptx-emit" --emit checks_merge.ir > "$out/merge.ptx" \
  && "$root/build/pathb-ptx-emit" --emit --check-merge=off checks_merge.ir > "$out/nomerge.ptx" || fail=1
traps=$(grep -c 'trap;' "$out/merge.ptx" || true)
after_ld=$(awk '/trap;/{t=NR} /^ *ld\.s32/{l=NR} /^ *st\./{s=NR} END{print (t>l && t<s) ? "yes" : "no"}' "$out/merge.ptx")
if [ "$traps" = 1 ] && [ "$after_ld" = yes ] && [ "$(grep -c 'or.pred' "$out/merge.ptx")" = 3 ] \
   && [ "$(grep -c 'trap;' "$out/nomerge.ptx")" = 4 ]; then
  echo "merged checks: ok"
else
  echo "merged checks: FAIL (traps $traps, after the loads $after_ld)"; fail=1
fi
# 1c. a run tests each value once: checks_dedupe.ir checks p before each of its three loads (three copies of one
# register in the PTX), then out; the trap's condition ORs the two distinct tests.
if "$root/build/pathb-ptx-emit" --emit checks_dedupe.ir > "$out/dedupe.ptx" \
   && [ "$(grep -c 'trap;' "$out/dedupe.ptx")" = 1 ] && [ "$(grep -c 'or.pred' "$out/dedupe.ptx")" = 1 ]; then
  echo "merged checks, repeated tests: ok"
else
  echo "merged checks, repeated tests: FAIL"; fail=1
fi
# 1d. a vector load stays in the run: checks_vecload.cpp's two index checks share one trap after both ld.global.v4 rows
# (a trap before each kept the loads apart); --check-merge=off keeps two traps.
if "$root/scripts/pathb-dump.rb" --ir --freestanding checks_vecload.cpp > "$out/vecload.ir" \
   && "$root/build/pathb-ptx-emit" --emit "$out/vecload.ir" > "$out/vecload.ptx" \
   && "$root/build/pathb-ptx-emit" --emit --check-merge=off "$out/vecload.ir" > "$out/vecload-off.ptx" \
   && [ "$(grep -c 'trap;' "$out/vecload.ptx")" = 1 ] && [ "$(grep -c 'trap;' "$out/vecload-off.ptx")" = 2 ] \
   && [ "$(awk '/trap;/{t=NR} /ld\.global\.v4/{l=NR} END{print (t>l) ? "yes" : "no"}' "$out/vecload.ptx")" = yes ]; then
  echo "merged checks, vector loads: ok"
else
  echo "merged checks, vector loads: FAIL"; fail=1
fi

# 2. shared memory: the .shared declaration and the barrier are in the PTX; the reversal gives 0 mismatches.
lower shared.cpp "$out/shared"
if grep -q "^.shared .align 4 .b8 tile\[512\];" "$out/shared.ptx" && grep -q "bar.sync 0;" "$out/shared.ptx"; then
  echo "shared lowering: ok"
else
  echo "shared lowering: FAIL"; fail=1
fi
k=_Z13reverse_blockPKfPf
if "$out/launch_shared" "$out/shared.cubin" $k; then echo "run shared: ok"; else echo "run shared: FAIL"; fail=1; fi

# 3. mutant: the in-bounds index (tile[t] for tile[127 - t]) must fail the same run.
sed 's/out\[g\] = tile\[127 - t\];/out[g] = tile[t];/' shared.cpp > "$out/mut_index.cpp"
lower "$out/mut_index.cpp" "$out/mut_index"
if "$out/launch_shared" "$out/mut_index.cubin" $k >/dev/null 2>&1; then
  echo "mutant shared index: FAIL (not caught)"; fail=1
else
  echo "mutant shared index: caught"
fi

# 4. proved checks (pathb-ptx-emit --check-prove, on by default): once proved.cpp's __builtin_assume(tid < 128) has held,
# its two tile indexes are below 128, so their checks go and only the assume's own check traps (a warp vote); with
# --check-prove=off the index checks stay. The kernel runs for this machine's GPU (ptxas for its SM): a 32 x 4 block
# gives the reversal, and a 16 x 8 block fails the assume and must trap. Mutant: an index one past the tile keeps its
# check, and the 32 x 4 block then traps at it.
sm=$(nvidia-smi --query-gpu=compute_cap --format=csv,noheader 2>/dev/null | head -1 | tr -d '. ')
gcc -O2 -Wall -I"$cuda/include" -L"$cuda/lib64" launch_proved.c -o "$out/launch_proved" -lcudart
lower_sm() { # lower_sm SRC.cpp OUT [EMITTER OPTIONS]: as lower, for the GPU's SM
  local src=$1 o=$2; shift 2
  "$root/scripts/pathb-dump.rb" --ir --freestanding "$src" > "$o.ir" \
    && "$root/build/pathb-ptx-emit" --emit --sm="$sm" "$@" "$o.ir" > "$o.ptx" \
    && "$cuda/bin/ptxas" -arch=sm_"$sm" "$o.ptx" -o "$o.cubin"
}
k=_Z12reverse_tilePKfPf
lower_sm proved.cpp "$out/proved" && lower_sm proved.cpp "$out/unproved" --check-prove=off || fail=1
if [ "$(grep -c 'trap;' "$out/proved.ptx")" = 1 ] && grep -q 'vote.sync.any.pred' "$out/proved.ptx" \
   && ! grep -q 'setp.ge.u32 .*, 128;' "$out/proved.ptx" && [ "$(grep -c 'setp.ge.u32 .*, 128;' "$out/unproved.ptx")" = 2 ]; then
  echo "proved checks: ok"
else
  echo "proved checks: FAIL"; fail=1
fi
# 4b. the assume's warp trap is held to the end of its straight run (--assume-sink, on by default): in[tid] is read
# before it, the tile store still comes after it; with --assume-sink=off it stays before the load. The 16 x 8 run below
# shows that the sunk trap still stops the kernel before anything is written.
lower_sm proved.cpp "$out/unsunk" --assume-sink=off || fail=1
line_of() { grep -n -m1 -E "$1" "$2" | cut -d: -f1; }
ld=$(line_of 'ld\.global\.f32' "$out/proved.ptx"); tr=$(line_of 'trap;' "$out/proved.ptx"); st=$(line_of 'st\.shared' "$out/proved.ptx")
uld=$(line_of 'ld\.global\.f32' "$out/unsunk.ptx"); utr=$(line_of 'trap;' "$out/unsunk.ptx")
if [ -n "$ld" ] && [ -n "$tr" ] && [ -n "$st" ] && [ "$ld" -lt "$tr" ] && [ "$tr" -lt "$st" ] && [ "$utr" -lt "$uld" ]; then
  echo "assume trap sunk past the load: ok"
else
  echo "assume trap sunk past the load: FAIL (load $ld trap $tr store $st; off: trap $utr load $uld)"; fail=1
fi
if "$out/launch_proved" "$out/proved.cubin" $k 32 4; then echo "run proved: ok"; else echo "run proved: FAIL"; fail=1; fi
st=0; "$out/launch_proved" "$out/proved.cubin" $k 16 8 >/dev/null 2>&1 || st=$?
if [ $st = 3 ]; then echo "run proved, false assume traps: ok"; else echo "run proved, false assume traps: FAIL ($st)"; fail=1; fi
sed 's/tile\[32 \* y + (x & 31)\] = in\[tid\];/tile[32 * y + (x \& 31) + 1] = in[tid];/' proved.cpp > "$out/mut_proved.cpp"
lower_sm "$out/mut_proved.cpp" "$out/mut_proved" || fail=1
st=0; "$out/launch_proved" "$out/mut_proved.cubin" $k 32 4 >/dev/null 2>&1 || st=$?
if [ "$(grep -c 'setp.ge.u32 .*, 128;' "$out/mut_proved.ptx")" = 1 ] && [ $st = 3 ]; then
  echo "mutant proved index: caught"
else
  echo "mutant proved index: FAIL (not caught: status $st)"; fail=1
fi

# 5. hoisted checks (pathb-ptx-emit --check-hoist, on by default): hoist.cpp's loop reads *(x + i * 32 + t) on every trip;
# its null check tests the parameter x once, before the loop's head label, under the loop's entry test, and the loop has
# no trap left (with --check-hoist=off the trap is inside). A null x with n == 0 does not trap, with n == 4 it does.
# Mutants: a loop body that leaves before its read (a break first), and one with a label a goto enters by, keep their
# checks inside.
in_loop_traps() { # the traps between the label a later bra goes back to and that bra
  awk '/^\$L[0-9]+:/ { lab[substr($1, 1, length($1) - 1)] = NR } /trap;/ { tr[NR] = 1 }
       /bra \$L[0-9]+;/ { l = $NF; sub(/;/, "", l); if (l in lab && lab[l] < NR) for (i = lab[l]; i < NR; i++) if (i in tr) n++ }
       END { print n + 0 }' "$1"
}
gcc -O2 -Wall -I"$cuda/include" -L"$cuda/lib64" launch_hoist.c -o "$out/launch_hoist" -lcudart
k=_Z10sum_columnPKfPfi
lower_sm hoist.cpp "$out/hoist" && lower_sm hoist.cpp "$out/nohoist" --check-hoist=off || fail=1
if [ "$(in_loop_traps "$out/hoist.ptx")" = 0 ] && [ "$(in_loop_traps "$out/nohoist.ptx")" = 1 ] \
   && grep -q 'and.pred' "$out/hoist.ptx"; then
  echo "hoisted checks: ok"
else
  echo "hoisted checks: FAIL"; fail=1
fi
if "$out/launch_hoist" "$out/hoist.cubin" $k ok 37; then echo "run hoist: ok"; else echo "run hoist: FAIL"; fail=1; fi
if "$out/launch_hoist" "$out/hoist.cubin" $k null 0; then echo "run hoist, null x and no trip: ok"; else echo "run hoist, null x and no trip: FAIL"; fail=1; fi
st=0; "$out/launch_hoist" "$out/hoist.cubin" $k null 4 >/dev/null 2>&1 || st=$?
if [ $st = 3 ]; then echo "run hoist, null x traps: ok"; else echo "run hoist, null x traps: FAIL ($st)"; fail=1; fi
sed 's/for (int i = 0; i < n; i++) s += \*(x + i \* 32 + t);/for (int i = 0; i < n; i++) { if (s > 1e30f) break; s += *(x + i * 32 + t); }/' hoist.cpp > "$out/mut_hoist.cpp"
lower_sm "$out/mut_hoist.cpp" "$out/mut_hoist" || fail=1
if [ "$(in_loop_traps "$out/mut_hoist.ptx")" = 1 ]; then echo "mutant hoist past a break: kept"; else echo "mutant hoist past a break: FAIL"; fail=1; fi
# a label in the body (a goto may enter the loop without passing the preheader): the check stays inside
sed 's/for (int i = 0; i < n; i++) s += \*(x + i \* 32 + t);/int i = 0; if (n > 1000) goto in; for (; i < n; i++) { s += *(x + i * 32 + t); in: ; }/' hoist.cpp > "$out/mut_hoist_label.cpp"
lower_sm "$out/mut_hoist_label.cpp" "$out/mut_hoist_label" || fail=1
if [ "$(in_loop_traps "$out/mut_hoist_label.ptx")" -ge 1 ]; then echo "mutant hoist into a labelled body: kept"; else echo "mutant hoist into a labelled body: FAIL"; fail=1; fi
# hoist2.cpp: the pointer local is null, then x, before any read: its root is x and the check is hoisted. Mutant: x only
# under a condition (the null may be read): the check stays in the loop.
lower_sm hoist2.cpp "$out/hoist2" || fail=1
sed 's/^  p = x;/  if (n > 100) p = x;/' hoist2.cpp > "$out/mut_hoist2.cpp"
lower_sm "$out/mut_hoist2.cpp" "$out/mut_hoist2" || fail=1
if [ "$(in_loop_traps "$out/hoist2.ptx")" = 0 ] && [ "$(in_loop_traps "$out/mut_hoist2.ptx")" = 1 ]; then
  echo "hoisted checks, overwritten null: ok"
else
  echo "hoisted checks, overwritten null: FAIL"; fail=1
fi

# 5b. a helper's check tests its argument's root (hoist3.cpp): x is tested once, for the two helpers' read and the kernel's
# own after them. Mutant: a helper that may set its parameter to null keeps the test of what it reads.
lower_sm hoist3.cpp "$out/hoist3" || fail=1
sed 's/^static inline float load_at(const float \*p) { return \*p; }/static inline float load_at(const float *p) { if ((unsigned long)p == 1) p = nullptr; return *p; }/' \
  hoist3.cpp > "$out/mut_hoist3.cpp"
lower_sm "$out/mut_hoist3.cpp" "$out/mut_hoist3" || fail=1
if [ "$(grep -c 'setp.eq.u64 .*, 0;' "$out/hoist3.ptx")" = 1 ] && [ "$(grep -c 'setp.eq.u64 .*, 0;' "$out/mut_hoist3.ptx")" -ge 2 ]; then
  echo "checks of helpers' arguments: ok"
else
  echo "checks of helpers' arguments: FAIL"; fail=1
fi
k=_Z11sum_column3PKfPfi
if "$out/launch_hoist" "$out/hoist3.cubin" $k ok 2; then echo "run hoist3: ok"; else echo "run hoist3: FAIL"; fail=1; fi
st=0; "$out/launch_hoist" "$out/hoist3.cubin" $k null 2 >/dev/null 2>&1 || st=$?
if [ $st = 3 ]; then echo "run hoist3, null x traps: ok"; else echo "run hoist3, null x traps: FAIL ($st)"; fail=1; fi

# 6. dominated checks (pathb-ptx-emit --check-prove): dominated.cpp checks tile[y - 1][x] at each access; a check of the
# same thread-invariant value as a passed check that dominates it, against no larger a bound, goes: one check of y - 1
# and two of x (the y == 0 branch keeps its first); with --check-prove=off five of each (the tile[0], tile[1] and tile[2]
# of the y == 0 branch are checked against 3 too). 32 x 4 threads give the sums; 32 x 5 fail the first check and trap.
gcc -O2 -Wall -I"$cuda/include" -L"$cuda/lib64" launch_dominated.c -o "$out/launch_dominated" -lcudart
k=_Z5stagePKfPf
lower_sm dominated.cpp "$out/dominated" && lower_sm dominated.cpp "$out/undominated" --check-prove=off || fail=1
if [ "$(grep -c 'setp.ge.u32 .*, 3;' "$out/dominated.ptx")" = 1 ] && [ "$(grep -c 'setp.ge.u32 .*, 32;' "$out/dominated.ptx")" = 2 ] \
   && [ "$(grep -c 'setp.ge.u32 .*, 3;' "$out/undominated.ptx")" = 5 ] && [ "$(grep -c 'setp.ge.u32 .*, 32;' "$out/undominated.ptx")" = 5 ]; then
  echo "dominated checks: ok"
else
  echo "dominated checks: FAIL"; fail=1
fi
if "$out/launch_dominated" "$out/dominated.cubin" $k 4; then echo "run dominated: ok"; else echo "run dominated: FAIL"; fail=1; fi
st=0; "$out/launch_dominated" "$out/dominated.cubin" $k 5 >/dev/null 2>&1 || st=$?
if [ $st = 3 ]; then echo "run dominated, y - 1 == 3 traps: ok"; else echo "run dominated, y - 1 == 3 traps: FAIL ($st)"; fail=1; fi

# 7. branch facts (pathb-ptx-emit --check-branch-facts, on by default): branch_facts.cpp's acc[j] after `if (j >= 1)
# break;`, tile[t] under `if (t < 64)`, red[tid] under `if (tid < 32)`, acc[tid] under `n != 1 && tid < 1` and
# tile[tid] under `if (tid < 64)` lose their checks; with --check-branch-facts=off all five stay. red[x] after the
# barrier keeps its check as the warp's trap (--check-vote, on by default; =off a thread's own). 32 x 4 threads give the
# results; 64 x 2 read red[x] with x >= 32 and must trap. Mutants: a bound one larger (t < 65, j >= 2, tid < 2) and a
# write of t between its test and tile[t] keep their checks, and the 32 x 4 block then traps at them.
gcc -O2 -Wall -I"$cuda/include" -L"$cuda/lib64" launch_bfacts.c -o "$out/launch_bfacts" -lcudart
k=_Z6bfactsPKfPfi
lower_sm branch_facts.cpp "$out/bf" && lower_sm branch_facts.cpp "$out/nobf" --check-branch-facts=off \
  && lower_sm branch_facts.cpp "$out/novote" --check-vote=off || fail=1
if [ "$(grep -c 'setp.ge.u32' "$out/bf.ptx")" = 1 ] && [ "$(grep -c 'setp.ge.u32' "$out/nobf.ptx")" = 6 ] \
   && [ "$(grep -c 'vote.sync.any.pred' "$out/bf.ptx")" = 1 ] && [ "$(grep -c 'vote.sync.any.pred' "$out/novote.ptx")" = 0 ]; then
  echo "branch facts: ok"
else
  echo "branch facts: FAIL"; fail=1
fi
if "$out/launch_bfacts" "$out/bf.cubin" $k 32 4; then echo "run branch facts: ok"; else echo "run branch facts: FAIL"; fail=1; fi
st=0; "$out/launch_bfacts" "$out/bf.cubin" $k 64 2 >/dev/null 2>&1 || st=$?
if [ $st = 3 ]; then echo "run branch facts, x >= 32 traps the warp: ok"; else echo "run branch facts, x >= 32 traps the warp: FAIL ($st)"; fail=1; fi
bf_mutant() { # bf_mutant NAME SED: the mutant keeps one more check, and the 32 x 4 block traps
  sed "$2" branch_facts.cpp > "$out/$1.cpp"
  if cmp -s branch_facts.cpp "$out/$1.cpp"; then echo "mutant $1: FAIL (no change)"; fail=1; return; fi
  lower_sm "$out/$1.cpp" "$out/$1" || { fail=1; return; }
  local s=0; "$out/launch_bfacts" "$out/$1.cubin" $k 32 4 >/dev/null 2>&1 || s=$?
  if [ "$(grep -c 'setp.ge.u32' "$out/$1.ptx")" = 2 ] && [ $s = 3 ]; then echo "mutant $1: caught"
  else echo "mutant $1: FAIL (status $s, $(grep -c 'setp.ge.u32' "$out/$1.ptx") checks)"; fail=1; fi
}
bf_mutant bf_bound 's/if (t < 64) tile\[t\] = in\[t\];/if (t < 65) tile[t] = in[t \& 63];/'
bf_mutant bf_break 's/if (j >= 1) break;/if (j >= 2) break;/'
bf_mutant bf_and 's/if (n != 1 \&\& tid < 1)/if (n != 1 \&\& tid < 2)/'
bf_mutant bf_write 's/if (t < 64) tile\[t\] = in\[t\];/if (t < 64) { if (n == 2) t = t + 1; tile[t] = in[t - 1]; }/'

exit $fail
