#!/usr/bin/env bash
# Census of Path B proof verification (scripts/pathb-proof) over first-party C++ files.
# Modeled after scripts/pathb-borrowck-census.sh: each file is lowered with
# `scripts/pathb-dump.rb --ir --proof`, checked with the default self-hosted Ruby prover
# (no external Lean/Lake/Z3 required), and its IR is deleted at once.
#
# Usage: scripts/pathb-proof-census.sh [-j JOBS] [-t SECONDS] [-o OUTDIR] [-l LISTFILE] [--all] [FILE.cpp...]
#   default files: git ls-files lib/ tools/ src/ and top-level *.cpp/*.cc (not 3rd/, tests/, build/)
#   default -j 4, -t 120 (per step: dump, check), -o build/proof-census
# Output: OUTDIR/summary.tsv, one line per file:
#   file  dump_rc  check_rc  proved  refuted  unknown  unsupported
# plus OUTDIR/NAME.err for non-zero exits and OUTDIR/totals.txt.
set -u
cd "$(dirname "$0")/.."
jobs=4; tmo=120; out=build/proof-census; list=""; prover_args=()
while [ $# -gt 0 ]; do
  case "$1" in
    -j) jobs="$2"; shift 2 ;;
    -t) tmo="$2"; shift 2 ;;
    -o) out="$2"; shift 2 ;;
    -l) list="$2"; shift 2 ;;
    --all|--check-nan|--lean-kernel|--self-hosted) prover_args+=("$1"); shift ;;
    --) shift; break ;;
    -*) echo "usage: $0 [-j JOBS] [-t SECONDS] [-o OUTDIR] [-l LISTFILE] [--all] [FILE.cpp...]" >&2; exit 2 ;;
    *) break ;;
  esac
done

mkdir -p "$out"; out=$(cd "$out" && pwd)
if [ $# -gt 0 ]; then printf '%s\n' "$@" > "$out/files.txt"
elif [ -n "$list" ]; then cp "$list" "$out/files.txt"
else git ls-files | grep -E '^(lib|tools|src)/.*\.(cpp|cc)$|^[^/]+\.(cpp|cc)$' > "$out/files.txt"; fi
: > "$out/summary.tsv"

export CENSUS_INC="${CENSUS_INC:--Ilib/ast -Ilib/ast/rb -Ilib/ast/cmake -Itests/mrbbc/runtime -Itests/mrbbc/runtime/mruby_compat}"
export PROOF_ARGS="${prover_args[*]:-}"

extra_inc() {
  case $1 in
    lib/poly/nfcpoly_php.cpp) echo "-Itools/phpfe/runtime";;
    lib/poly/nfcpoly_python.cpp) python3 -c 'import sysconfig; print("-I" + sysconfig.get_paths()["include"])' 2>/dev/null;;
    tools/onnx-remote-workers/hexagon/*) echo "-I3rd/onnx-remote-transport -Itools/onnx-remote-workers/hexagon/test/stub";;
    tools/mrbbc/mrb_lower.cpp) echo "--pending_instantiations=200";;
    tools/onnx-remote-workers/axcl/*) echo "-I3rd/onnx-remote-transport -Itools/onnx-remote-workers/axcl/test/axcl_stub";;
  esac
}

one() {
  f=$1; out=$2; tmo=$3; n=$(echo "$f" | tr '/' '_'); ir="$out/$n.ir"
  inc="$CENSUS_INC $(extra_inc "$f")"
  contract_hdr="lib/proof_cpp_contract.h"
  hdr_arg=""
  [ -f "$contract_hdr" ] && hdr_arg="-include $contract_hdr"
  timeout "$tmo" scripts/pathb-dump.rb --ir --proof $hdr_arg $inc "$f" > "$ir" 2> "$out/$n.dump.err"; drc=$?
  if [ $drc -ne 0 ] && grep -q 'front end crashed' "$out/$n.dump.err"; then
    timeout "$tmo" scripts/pathb-dump.rb --ir --proof --max_depth_constexpr_call=1 $hdr_arg $inc "$f" > "$ir" 2> "$out/$n.dump.err"; drc=$?
  fi
  if [ $drc -ne 0 ]; then
    rm -f "$ir"
    printf '%s\t%s\t-\t0\t0\t0\t0\n' "$f" "$drc" >> "$out/summary.tsv"
    return
  fi
  # shellcheck disable=SC2086
  timeout "$tmo" scripts/pathb-proof --ir-file $PROOF_ARGS "$ir" > "$out/$n.out" 2> "$out/$n.err"; crc=$?
  rm -f "$ir"
  proved=$(grep -c '→ proved' "$out/$n.out" || true)
  refuted=$(grep -c '\[counterexample\]' "$out/$n.out" || true)
  unknown=$(grep -c '\[unknown\]' "$out/$n.out" || true)
  unsup=$(grep -c '\[unsupported\]' "$out/$n.out" || true)
  [ "$crc" -eq 0 ] && rm -f "$out/$n.out" "$out/$n.err"
  printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$f" "$drc" "$crc" "$proved" "$refuted" "$unknown" "$unsup" >> "$out/summary.tsv"
}
export -f one extra_inc

xargs -a "$out/files.txt" -d '\n' wc -c 2>/dev/null | grep -v ' total$' | sort -n | awk '{print $2}' \
  | xargs -d '\n' -P "$jobs" -I{} bash -c 'one "$@"' _ {} "$out" "$tmo"

awk -F'\t' '{
  n++
  if ($2 != 0) sk++
  else { c[$3]++; p+=$4; r+=$5; u+=$6; s+=$7 }
} END {
  printf "files %d, not dumped %d, check rc 0:%d 1:%d 124:%d other:%d; proved %d, refuted %d, unknown %d, unsupported %d\n",
    n, sk, c[0], c[1], c[124], (n-sk-c[0]-c[1]-c[124]), p, r, u, s
}' "$out/summary.tsv" | tee "$out/totals.txt"
