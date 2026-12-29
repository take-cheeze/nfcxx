#!/usr/bin/env bash
# The proved lowering (lean/PathBProved, docs/notes/lean-pathb.md "A proved lowering") against the exporter.
#
# 1. Lean checks Proved.lean: the theorems that the dump of each fixture function computes the Lean definition, with
#    no axioms beyond Lean's own.
# 2. The dump scripts/lean-pathb-run.sh writes for the fixture holds, at each function's index, the text of the module
#    those theorems are about (`PathBProved.compileProg Fx.prog`), and the exporter reports that it took each of
#    them from the proved lowering.
# 3. The program built from that dump prints what Lean evaluates the entry to.
# 4. With LEANPATHB_PROVED=off the dump is the same bytes: the proved lowering changes nothing the exporter wrote.
# 5. A function outside the fragment is written by the exporter as before, and is still called from one inside.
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
lib="$root/lean/.lake/build/lib"
fns="Fx.entry Fx.sumList Fx.upTo Fx.getOr Fx.firstBig Fx.norm1 Fx.swap Fx.mkPt Fx.pick Fx.sumTo Fx.band Fx.eqn Fx.isSmall
  Fx.clampAdd Fx.fact Fx.poly Fx.atMost Fx.greet Fx.twoIfs"

# 1. The theorems.
if ! LD_LIBRARY_PATH="$lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" LEAN_PATH="$lib" \
    lean --load-dynlib="$lib/libLeanPathB-Export-1.so" "$here/Proved.lean" > "$work/check" 2>&1 ||
   grep -q 'error\|sorry' "$work/check"; then
  cat "$work/check"; echo "FAIL: Proved.lean does not check"; fail=1
fi
naxioms=$(grep -c 'depends on axioms' "$work/check")
if [ "$naxioms" -ne 20 ] ||
   grep 'depends on axioms' "$work/check" | grep -v 'depends on axioms: \[propext, Classical.choice, Quot.sound\]$'; then
  echo "FAIL: want 20 theorems on Lean's own axioms only, got $naxioms"; fail=1
fi
want=$(sed -n 's/^entry //p' "$work/check")

# 2 and 3. The dump of the pipeline, from the definitions alone, and the program.
sed '/^-- end of the definitions/,$d' "$here/Proved.lean" > "$work/Defs.lean"
grep -q '^def entry' "$work/Defs.lean" && ! grep -q '^pathb_proved_prog' "$work/Defs.lean" ||
  { echo "FAIL: the definitions of Proved.lean are not marked off"; fail=1; }
got=$(LEANPATHB_WORK="$work/on" LEANPATHB_PROVED_REPORT="$work/report" \
  bash "$root/scripts/lean-pathb-run.sh" "$work/Defs.lean" Fx.entry 2>&1)
if [ -z "$want" ] || [ "$got" != "$want" ]; then
  echo "FAIL: the program prints [$got], Lean evaluates the entry to [$want]"; fail=1
fi
for f in $fns; do
  grep -q "^proved [0-9]* $f\$" "$work/report" 2>/dev/null || { echo "FAIL: $f was not written by the proved lowering"; fail=1; }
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
  exit(bad == 0 ? 0 : 1)' "$work/check" "$work/on/out.lcnf" > "$work/same" 2> "$work/same.err"; then
  cat "$work/same.err"; echo "FAIL: the dump differs from the proved module (indices of the dump: $(grep -c '^(fun ' "$work/on/out.lcnf" 2>/dev/null) functions)"
  cat "$work/report" 2>/dev/null
  fail=1
fi
nsame=$(wc -l < "$work/same" | tr -d ' ')
[ "$nsame" -eq 20 ] || { echo "FAIL: want 20 functions compared, got $nsame"; fail=1; }

# 4. Off: the same bytes.
if ! LEANPATHB_PROVED=off LEANPATHB_WORK="$work/off" bash "$root/scripts/lean-pathb-run.sh" "$work/Defs.lean" Fx.entry \
    > /dev/null 2>&1 || ! cmp -s "$work/on/out.lcnf" "$work/off/out.lcnf"; then
  echo "FAIL: LEANPATHB_PROVED=off changes the dump"; fail=1
fi

# 5. A callee outside the fragment.
got=$(LEANPATHB_PROVED_REPORT="$work/report2" bash "$root/scripts/lean-pathb-run.sh" "$work/Defs.lean" Fx.mixed 2>&1)
[ "$got" = 24 ] || { echo "FAIL: Fx.mixed prints [$got], want 24"; fail=1; }
grep -q '^proved [0-9]* Fx.mixed$' "$work/report2" 2>/dev/null || { echo "FAIL: Fx.mixed was not written by the proved lowering"; fail=1; }
grep -q '^own [0-9]* Fx.twoLen: ' "$work/report2" 2>/dev/null || { echo "FAIL: Fx.twoLen was not left to the exporter"; fail=1; }

if [ "$fail" -ne 0 ]; then
  echo "lean-pathb/proved: FAILED"
  exit 1
fi
echo "lean-pathb/proved: 20 theorems on Lean's own axioms, $nsame functions of the dump are the text of the proved module, program output $want"
