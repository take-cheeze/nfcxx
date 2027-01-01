#!/usr/bin/env bash
# The proved lowering (lean/PathBProved, docs/notes/lean-pathb.md "A proved lowering") against the exporter.
#
# For Proved.lean, for Wider.lean (what the lowering took in second) and for Arrays.lean (in third):
# 1. Lean checks the file: the theorems that the dump of each fixture function computes the Lean definition, with
#    no axioms beyond Lean's own.
# 2. The dump scripts/lean-pathb-run.sh writes for the fixture holds, at each function's index, the text of the module
#    those theorems are about (`PathBProved.compileProg Fx.prog`), and the exporter reports that it took each of
#    them from the proved lowering.
# 3. The program built from that dump prints what Lean evaluates the entry to.
# 4. With LEANPATHB_PROVED=off the dump is the same bytes: the proved lowering changes nothing the exporter wrote.
# Then:
# 5. A function outside the fragment is written by the exporter as before, and is still called from one inside.
# 6. Functions that use `bind` of `Except` are written by the proved lowering, and the program runs.
#
# Exit 77 (skip) when lean, lake, ruby, or a code generator is not available.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
qbe=${QBE:-$(ruby "$root/scripts/pathb-cg.rb")}
if ! command -v lean >/dev/null 2>&1 || ! command -v lake >/dev/null 2>&1 || ! command -v ruby >/dev/null 2>&1 ||
   [ -z "$qbe" ] || [ ! -x "$qbe" ]; then
  echo "SKIP tests/lean-pathb/proved: need lean, lake, ruby, and a code generator (scripts/pathb-cg.rb, or QBE=path)"
  exit 77
fi
(cd "$root/lean" && lake build PathBProved LeanPathB >/dev/null) || { echo "FAIL: lake build"; exit 1; }
export LEANPATHB_SKIP_LAKE=1 QBE="$qbe"
work=$(mktemp -d "${TMPDIR:-/tmp}/lean-pathb-proved-XXXXXX")
trap 'rm -rf "$work"' EXIT
fail=0
lib="$root/lean/.lake/build/lib/lean"
# The exporter's modules as Lake precompiled them, in import order (scripts/lean-pathb-run.sh loads the same).
dynlibs=()
for l in "$lib/../libnfcxx__lean_PathBProved.so" "$lib/nfcxx__lean_LeanPathB_Compat.so" \
    "$lib/nfcxx__lean_LeanPathB_Proved.so" "$lib/nfcxx__lean_LeanPathB_Export.so" "$lib/nfcxx__lean_LeanPathB_ProvedCmd.so"; do
  [ -f "$l" ] && dynlibs+=(--load-dynlib="$l")
done
# check FILE ENTRY NTHEOREMS NFUNCTIONS FN...: steps 1 to 4 for one file of definitions and theorems.
check() {
  local file=$1 entry=$2 nthm=$3 nfun=$4; shift 4
  local tag; tag=$(basename "$file" .lean)
  # 1. The theorems.
  if ! LD_LIBRARY_PATH="$lib/..:$lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" LEAN_PATH="$lib" \
      lean "${dynlibs[@]}" "$file" > "$work/$tag.check" 2>&1 ||
     grep -q 'error\|sorry' "$work/$tag.check"; then
    cat "$work/$tag.check"; echo "FAIL: $tag.lean does not check"; fail=1
  fi
  local naxioms; naxioms=$(grep -c 'depends on axioms' "$work/$tag.check")
  if [ "$naxioms" -ne "$nthm" ] ||
     grep 'depends on axioms' "$work/$tag.check" | grep -v 'depends on axioms: \[propext, Classical.choice, Quot.sound\]$'; then
    echo "FAIL: $tag.lean: want $nthm theorems on Lean's own axioms only, got $naxioms"; fail=1
  fi
  local want; want=$(sed -n 's/^entry //p' "$work/$tag.check")

  # 2 and 3. The dump of the pipeline, from the definitions alone, and the program.
  sed '/^-- end of the definitions/,$d' "$file" > "$work/$tag.Defs.lean"
  grep -q '^def entry' "$work/$tag.Defs.lean" && ! grep -q '^pathb_proved_prog' "$work/$tag.Defs.lean" ||
    { echo "FAIL: the definitions of $tag.lean are not marked off"; fail=1; }
  local got; got=$(LEANPATHB_WORK="$work/$tag.on" LEANPATHB_PROVED_REPORT="$work/$tag.report" \
    bash "$root/scripts/lean-pathb-run.sh" "$work/$tag.Defs.lean" "$entry" 2>&1)
  if [ -z "$want" ] || [ "$got" != "$want" ]; then
    echo "FAIL: $tag.lean: the program prints [$got], Lean evaluates the entry to [$want]"; fail=1
  fi
  local f
  for f in "$@"; do
    grep -q "^proved [0-9]* $f\$" "$work/$tag.report" 2>/dev/null ||
      { echo "FAIL: $f was not written by the proved lowering"; fail=1; }
  done
  if ! ruby -e '
    check, dump = ARGV
    forms = File.read(dump).split(/^(?=\(fun )/).drop(1).map(&:chomp)
    blocks = File.read(check).split(/^@@ /).drop(1)
    abort "no functions in the check output" if blocks.empty?
    bad = 0
    blocks.each do |b|
      head, text = b.split("\n", 2)
      i = Integer(head) rescue (warn "function #{head}"; bad += 1; next)
      text = text.to_s.chomp
      name = text[/\A\(fun (\S+)/, 1]
      if forms[i] == text
        puts "  #{i} #{name}"
      else
        warn "function #{i} (#{name}) of the dump is not the text of the proved module:\n#{forms[i]}\n--- proved:\n#{text}"
        bad += 1
      end
    end
    exit(bad == 0 ? 0 : 1)' "$work/$tag.check" "$work/$tag.on/out.lcnf" > "$work/$tag.same" 2> "$work/$tag.same.err"; then
    cat "$work/$tag.same.err"
    echo "FAIL: $tag.lean: the dump differs from the proved module (indices of the dump: $(grep -c '^(fun ' "$work/$tag.on/out.lcnf" 2>/dev/null) functions)"
    cat "$work/$tag.report" 2>/dev/null
    fail=1
  fi
  local nsame; nsame=$(wc -l < "$work/$tag.same" | tr -d ' ')
  [ "$nsame" -eq "$nfun" ] || { echo "FAIL: $tag.lean: want $nfun functions compared, got $nsame"; fail=1; }

  # 4. Off: the same bytes.
  if ! LEANPATHB_PROVED=off LEANPATHB_WORK="$work/$tag.off" bash "$root/scripts/lean-pathb-run.sh" \
      "$work/$tag.Defs.lean" "$entry" > /dev/null 2>&1 || ! cmp -s "$work/$tag.on/out.lcnf" "$work/$tag.off/out.lcnf"; then
    echo "FAIL: $tag.lean: LEANPATHB_PROVED=off changes the dump"; fail=1
  fi
  summary="$summary $tag.lean: $nthm theorems on Lean's own axioms, $nsame functions of the dump are the text of the proved module, program output $want;"
}
summary=
check "$here/Proved.lean" Fx.entry 27 19 Fx.entry Fx.sumList Fx.upTo Fx.getOr Fx.firstBig Fx.norm1 Fx.swap Fx.mkPt \
  Fx.pick Fx.sumTo Fx.band Fx.eqn Fx.isSmall Fx.clampAdd Fx.fact Fx.poly Fx.atMost Fx.greet Fx.twoIfs
# What the lowering took in second: closures that are called, `==` through an instance, the `Except` dictionary.
check "$here/Wider.lean" Wx.entry 17 22 Wx.entry Wx.konst Wx.useMix Wx.eqVia Wx.instMixNat Wx.force Wx.lenPlus \
  Wx.getOk Wx.safeDiv Wx.pick Wx.notLt Wx.strNe Wx.samePt Wx.sumWith Wx.addK Wx.useTwice Wx.applyTwice \
  Wx.instDecidableEqPt Wx.mixNat
# What it took in third: arrays, `Int`, `UInt32`, the bit operations, `a[i]?` and `a[i]!`; every theorem of this
# file is stated and proved by `pathb_proved_theorem`, and the file holds what the command says of the functions
# it refuses (`#guard_msgs`: a difference is an error of step 1).
check "$here/Arrays.lean" Ax.entry 18 26 Ax.entry Ax.two Ax.at1 Ax.pushLen Ax.toL Ax.bang Ax.opt Ax.fill Ax.setAt \
  Ax.sumL Ax.wide Ax.bits Ax.clamp Ax.dist Ax.width Ax.grow Ax.shade Ax.rank Ax.grown Ax.score Ax.total \
  Ax.usesOwn Ax.viaClosure Ax.applyTo
grep -q '^own [0-9]* Ax.anyBig: ' "$work/Arrays.report" 2>/dev/null ||
  { echo "FAIL: Ax.anyBig (Array.any) was not left to the exporter"; fail=1; }

# 5. A callee outside the fragment.
got=$(LEANPATHB_PROVED_REPORT="$work/report2" bash "$root/scripts/lean-pathb-run.sh" "$work/Proved.Defs.lean" Fx.mixed 2>&1)
[ "$got" = 24 ] || { echo "FAIL: Fx.mixed prints [$got], want 24"; fail=1; }
grep -q '^proved [0-9]* Fx.mixed$' "$work/report2" 2>/dev/null || { echo "FAIL: Fx.mixed was not written by the proved lowering"; fail=1; }
grep -q '^own [0-9]* Fx.twoLen: ' "$work/report2" 2>/dev/null || { echo "FAIL: Fx.twoLen was not left to the exporter"; fail=1; }


# 6. `bind` of `Except`: the functions that use it are written by the proved lowering (the monad dictionary is no
# value: `bind` applied is a call of the exporter's wrapper, which calls the closure it is given), the program runs.
got=$(LEANPATHB_PROVED_REPORT="$work/report3" bash "$root/scripts/lean-pathb-run.sh" "$work/Wider.Defs.lean" Wx.monadic 2>&1)
[ "$got" = 30 ] || { echo "FAIL: Wx.monadic prints [$got], want 30"; fail=1; }
for f in Wx.monadic Wx.twoDivs Wx.safeDiv; do
  grep -q "^proved [0-9]* $f\$" "$work/report3" 2>/dev/null || { echo "FAIL: $f was not written by the proved lowering"; fail=1; }
done
[ "$(grep -c "^proved [0-9]* Wx.twoDivs._lam_" "$work/report3" 2>/dev/null)" -eq 2 ] ||
  { echo "FAIL: the lambdas of Wx.twoDivs were not written by the proved lowering"; fail=1; }

if [ "$fail" -ne 0 ]; then
  echo "lean-pathb/proved: FAILED"
  exit 1
fi
echo "lean-pathb/proved:$summary"
