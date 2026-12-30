#!/usr/bin/env bash
# The proved arithmetic (lean/Arith): polynomials in symbolic sizes, the range of an integer accumulator, the passes of a
# loop, the places of tensors in memory, chains of reshapes and transposes, equal values of two graphs, layers whose
# constants were folded into the weights, and how far apart two networks can be.
#
# Lean's kernel checks the proofs. The answers to cases.txt are computed by Lean's own build of the definitions
# (proved_arith) and by nfcxx's: LeanPathB -> lean_lower -> QBE, and -> C with and without threads, each through both
# library calls. They must agree. nfcxx's builds do without GMP here, with the runtime's own integers.
#
# Exit 77 (skip) when lean, lake, ruby, or a code generator is not available.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
# The code generator: QBE=... wins, else tools/pathb-cg.
qbe=${QBE:-$(ruby "$root/scripts/pathb-cg.rb")}
if ! command -v lean >/dev/null 2>&1 || ! command -v lake >/dev/null 2>&1 || ! command -v ruby >/dev/null 2>&1 ||
   [ -z "$qbe" ] || [ ! -x "$qbe" ]; then
  echo "SKIP tests/lean-pathb/arith: need lean, lake, ruby, and a code generator (scripts/pathb-cg.rb, or QBE=path)"
  exit 77
fi
(cd "$root/lean" && lake build Arith LeanPathB proved_arith >/dev/null) || { echo "FAIL: lake build"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/lean-pathb-arith-XXXXXX")
trap 'rm -rf "$work"' EXIT
fail=0

theorems="add_correct sub_correct mul_correct divide_correct equal_correct nonneg_correct compare_correct machine_eq
  range_sound range_attained noWrap_iff padded_sound padded_min_attained padded_max_attained dynamic_sound
  dynamic_attained maxDepth_safe maxDepth_tight maxDepth_u8s8 trips_correct runs_unique plan_covers plan_member
  plan_handover plan_apart arena_bounds View.fold_correct Requant.rnd_spec
  Requant.rnd_unique Requant.fl_float Requant.fl_nearest Requant.fl_even Requant.fl_error Requant.product_error
  Requant.differ_iff Requant.within_one_iff Graph.same_value
  Affine.near_correct Affine.layer_holds Affine.floorAt_holds Affine.ceilAt_holds Affine.negate_holds
  Affine.add_holds Affine.join_holds Affine.max_holds Affine.mean_holds Affine.within_holds
  Affine.rounded_holds Affine.close_self Affine.close_neg Affine.greatest_close Affine.least_close
  Affine.gentle_holds"
{ echo "import Arith"; for t in $theorems; do echo "#print axioms Nfcxx.Arith.$t"; done; } > "$work/Axioms.lean"
if ! (cd "$root/lean" && lake env lean "$work/Axioms.lean") > "$work/axioms" 2>&1 ||
   sed 's/propext\|Classical.choice\|Quot.sound//g' "$work/axioms" |
     grep -v 'depends on axioms: \[[, ]*\]$\|does not depend on any axioms$'; then
  cat "$work/axioms"; echo "FAIL: the theorems need more than Lean's own axioms"; fail=1
fi

mapfile -t requests < "$here/cases.txt"
for r in "${requests[@]}"; do
  "$root/lean/.lake/build/bin/proved_arith" "$r" | tr '\n' '/'; echo
done > "$work/want"
# Lean's build is what the other builds are compared with, so it is compared with answers written down: without that,
# a wrong edit of the text layer (Arith/Text.lean, which no theorem covers) changes every build alike and nothing fails.
# After a change that is meant: cp the file this names over tests/lean-pathb/arith/cases.want.
if ! cmp -s "$work/want" "$here/cases.want"; then
  diff "$here/cases.want" "$work/want" | head -n 12
  cp "$work/want" "${TMPDIR:-/tmp}/arith-cases.want"
  echo "FAIL: Lean's build answers differently from cases.want (the answers now: ${TMPDIR:-/tmp}/arith-cases.want)"; fail=1
fi

export LEANPATHB_SKIP_LAKE=1 LEANPATHB_GMP=0 QBE="$qbe"
run="$root/scripts/lean-pathb-run.sh"
printf 'import Arith\n' > "$work/Entry.lean"
if ! bash "$run" -l "$work/qbe.so" "$work/Entry.lean" Nfcxx.Arith.run > "$work/log" 2>&1 ||
   ! bash "$run" -c "$work/c" "$work/Entry.lean" Nfcxx.Arith.run > "$work/log" 2>&1 ||
   ! CFLAGS=-Werror=implicit-function-declaration sh "$work/c/build.sh" "$work/threads.so" > "$work/log" 2>&1 ||
   ! CFLAGS="-Werror=implicit-function-declaration -DLEANRT_NO_THREADS" sh "$work/c/build.sh" "$work/nothreads.so" \
     > "$work/log" 2>&1; then
  cat "$work/log"; echo "FAIL: building the arithmetic with nfcxx"; exit 1
fi
for v in qbe threads nothreads; do
  cc -O1 -I"$root/tests/lean-pathb/runtime" -o "$work/host-$v" "$here/host.c" "$work/$v.so" -Wl,-rpath,"$work" ||
    { fail=1; continue; }
  "$work/host-$v" "$here/cases.txt" > "$work/got-$v" || { tail -n 1 "$work/got-$v"; echo "FAIL: $v"; fail=1; }
  tr '\n' '/' < "$work/got-$v" > "$work/flat-$v"
  if tr -d '\n' < "$work/want" | cmp - "$work/flat-$v"; then echo "ok: ${#requests[@]} requests, $v"
  else echo "FAIL: the $v build differs from Lean's"; fail=1; fi
done
# The build without threads has the caller's stack only, a megabyte on WebAssembly: sums of 2000 terms in 256 kB.
ruby -e 'p = (0...2000).map { |i| "3 #{i}" }.join(","); puts "arith add/#{p}/#{p}"; puts "arith compare/#{p}/#{p}"' > "$work/long.txt"
if [ "$( (ulimit -s 256; "$work/host-nothreads" "$work/long.txt") | cut -c1-12 | tr '\n' ' ')" != "ok 6 0,6 1,6 2, ok eq " ]; then
  echo "FAIL: a sum of 2000 terms needs more than a 256 kB stack"; fail=1
fi
[ "$fail" = 0 ] && echo "PASS tests/lean-pathb/arith"
exit "$fail"
