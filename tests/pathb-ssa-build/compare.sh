#!/bin/bash
# The output of scripts/pathb-ssa-build against that of another revision of it: for each IR file, the QBE IL (--il), the
# assembly, stderr and the exit status, with the default options and with --no-opt, must be byte-identical. For a change
# that must not change the output (docs/notes/pathb-ssa-build.md, "Performance").
#   bash tests/pathb-ssa-build/compare.sh REV IR_OR_DIR...
# REV is the old revision (its scripts/ directory is checked out into a temporary directory); a directory argument stands
# for the *.ir files in it. IR files come from PATHB_KEEP=DIR NFCXX_PATH=b ./nfcxx FILE.cpp -o OUT. Both sides run the
# same generator (a copy of tools/pathb-cg's executable, or of NFCXX_QBE). PATHB_SSA_COMPARE_JOBS=N runs N at a time (default 4).
# Status 0 when every output is identical, 1 otherwise, 2 for usage.
repo=$(cd "$(dirname "$0")/../.." && pwd)
[ $# -ge 2 ] || { echo "usage: compare.sh REV IR_OR_DIR..." >&2; exit 2; }
rev=$1; shift
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
mkdir -p "$work/old" "$work/a" "$work/b"
git -C "$repo" archive "$rev" scripts | tar -x -C "$work/old" || { echo "compare.sh: cannot check out $rev" >&2; exit 2; }
cp "${NFCXX_QBE:-$(ruby "$repo/scripts/pathb-cg.rb")}" "$work/qbe" || exit 2
irs=()
for a in "$@"; do
  if [ -d "$a" ]; then for f in "$a"/*.ir; do [ -f "$f" ] && irs+=("$(cd "$(dirname "$f")" && pwd)/$(basename "$f")"); done
  else irs+=("$(cd "$(dirname "$a")" && pwd)/$(basename "$a")"); fi
done
[ ${#irs[@]} -gt 0 ] || { echo "compare.sh: no IR files" >&2; exit 2; }
# one run: SCRIPTS OUTDIR IR [FLAG]
run1() {
  local out=$2/$(basename "$3" .ir)${4:+.$4} target=()
  head -n 1 "$3" | grep -q '(pointer 4)' && target=(--target=i386)   # a 32-bit IR (pathb-dump --target=linux_i686)
  "$1/pathb-ssa-build" --qbe="$work/qbe" "${target[@]}" ${4:+--$4} --il="$out.il" -o "$out.s" "$3" 2> "$out.err"
  echo $? > "$out.rc"
  sed -i "s#$1#SCRIPTS#g" "$out.err"
}
export -f run1; export work
for ir in "${irs[@]}"; do
  for flag in "" no-opt; do
    printf '%s\0%s\0%s\0%s\0' "$work/old/scripts" "$work/a" "$ir" "$flag"
    printf '%s\0%s\0%s\0%s\0' "$repo/scripts" "$work/b" "$ir" "$flag"
  done
done | xargs -0 -n 4 -P "${PATHB_SSA_COMPARE_JOBS:-4}" bash -c 'run1 "$@"' _
if diff -r "$work/a" "$work/b" > "$work/diff"; then
  echo "identical: ${#irs[@]} IR files, default and --no-opt ($(ls "$work/b" | wc -l) outputs)"
  exit 0
fi
diff -rq "$work/a" "$work/b" | head -20
echo "compare.sh: outputs differ from $rev"
exit 1
