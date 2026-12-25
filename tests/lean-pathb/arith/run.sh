#!/usr/bin/env bash
# The proved arithmetic (lean/Arith): polynomials in symbolic sizes, the range of an integer accumulator, the passes of a
# loop, the places of tensors in memory, and chains of reshapes and transposes.
#
# Lean's kernel checks the proofs. The answers to cases.txt are computed by Lean's own build of the definitions
# (proved_arith) and by nfcxx's: LeanPathB -> lean_lower -> QBE, and -> C with and without threads, each through both
# library calls. They must agree, but for one thing: nfcxx's builds have no numbers beyond 64 bits here, and must refuse
# where Lean's answer, or a step on the way to it, needs one. Never another answer.
#
# Exit 77 (skip) when lean, lake, ruby, or QBE is not available.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
qbe=${QBE:-}
[ -n "$qbe" ] || for c in "$root/build/qbe/qbe" "$root/3rd/qbe/qbe"; do [ -x "$c" ] && { qbe=$c; break; }; done
if ! command -v lean >/dev/null 2>&1 || ! command -v lake >/dev/null 2>&1 || ! command -v ruby >/dev/null 2>&1 ||
   [ -z "$qbe" ] || [ ! -x "$qbe" ]; then
  echo "SKIP tests/lean-pathb/arith: need lean, lake, ruby, and QBE"
  exit 77
fi
(cd "$root/lean" && lake build Arith LeanPathB proved_arith >/dev/null) || { echo "FAIL: lake build"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/lean-pathb-arith-XXXXXX")
trap 'rm -rf "$work"' EXIT
fail=0

theorems="add_correct sub_correct mul_correct divide_correct equal_correct nonneg_correct compare_correct machine_eq
  range_sound range_attained noWrap_iff padded_sound padded_min_attained padded_max_attained dynamic_sound
  dynamic_attained maxDepth_safe maxDepth_tight maxDepth_u8s8 trips_correct runs_unique plan_covers plan_member
  plan_handover plan_apart arena_bounds View.fold_correct"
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
  if ! ruby - "$here/cases.txt" "$work/want" "$work/got-$v" <<'RUBY'
requests, want = ARGV[0, 2].map { |f| File.readlines(f, chomp: true) }
got = File.read(ARGV[2])
bad = refused = 0
requests.zip(want) do |r, w|
  w = w.tr('/', "\n")
  if got.start_with?(w) then got = got[w.size..]
  elsif got.start_with?("refused\n") && (r + w).scan(/\d+/).any? { |d| d.to_i > 2**31 }
    got = got["refused\n".size..]
    refused += 1
  else
    warn "#{r}: want #{w.inspect}, got #{got.lines.first(2).join.inspect}"
    bad += 1
    break
  end
end
warn "#{got.lines.size} lines too many" if bad.zero? && !got.empty?
puts "ok: #{requests.size} requests, #{refused} refused for their size" if bad.zero? && got.empty?
exit(bad.zero? && got.empty? && refused < requests.size / 10)
RUBY
  then echo "FAIL: the $v build differs from Lean's"; fail=1; fi
done
# The build without threads has the caller's stack only, a megabyte on WebAssembly: sums of 2000 terms in 256 kB.
ruby -e 'p = (0...2000).map { |i| "3 #{i}" }.join(","); puts "arith add/#{p}/#{p}"; puts "arith compare/#{p}/#{p}"' > "$work/long.txt"
if [ "$( (ulimit -s 256; "$work/host-nothreads" "$work/long.txt") | cut -c1-12 | tr '\n' ' ')" != "ok 6 0,6 1,6 2, ok eq " ]; then
  echo "FAIL: a sum of 2000 terms needs more than a 256 kB stack"; fail=1
fi
[ "$fail" = 0 ] && echo "PASS tests/lean-pathb/arith"
exit "$fail"
