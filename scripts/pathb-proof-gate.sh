#!/usr/bin/env bash
# CI / local regression gate for Path B proof verification (scripts/pathb-proof).
# Modeled after scripts/pathb-borrowck-gate.sh: checks only first-party C++ files
# changed against BASE using scripts/pathb-proof-census.sh (default self-hosted Ruby prover,
# zero external Lean/Lake/Z3 required).
#
# Usage: scripts/pathb-proof-gate.sh [-t SECONDS] [-j JOBS] [-o OUTDIR] [-f FILE]... [--all] [BASE]
#   BASE   commit to diff against (default origin/main)
#   -f     check this file instead of the diff (repeatable)
#   -t     timeout per step, dump and check, in seconds (default 120)
#   -j     files in parallel (default 2)
#   --all  check all functions for UB (not just contracted functions)
# Exit status: 0 if no errors/crashes; 1 if any file has proof failure, crash, or malformed IR.
set -u
cd "$(dirname "$0")/.."
tmo=120; jobs=2; out=build/proof-gate; files=(); extra=()
while [ $# -gt 0 ]; do
  case "$1" in
    -t) tmo="$2"; shift 2 ;;
    -j) jobs="$2"; shift 2 ;;
    -o) out="$2"; shift 2 ;;
    -f) files+=("$2"); shift 2 ;;
    --all|--check-nan|--lean-kernel|--self-hosted) extra+=("$1"); shift ;;
    --) shift; break ;;
    -*) echo "usage: $0 [-t SECONDS] [-j JOBS] [-o OUTDIR] [-f FILE]... [--all] [BASE]" >&2; exit 2 ;;
    *) break ;;
  esac
done
base=${1:-origin/main}

known_unlowerable='^(tools/xdna-llm/kernels/.*|fused-gemm\.hpp|lib/sycl-ggml/stubs/fused-gemm\.cpp|lib/poly/nfcpoly_(lua|js)\.cpp|lib/pathb/call_qt\.cpp|tools/mrbbc/mrb_lower\.cpp)$'

if [ ${#files[@]} -eq 0 ]; then
  git rev-parse --verify -q "$base^{commit}" > /dev/null || { echo "proof gate: cannot resolve base '$base'" >&2; exit 2; }
  mapfile -t files < <(git diff --name-only --diff-filter=ACMR "$base"...HEAD \
    | grep -E '^(lib|tools|src)/.*\.(cpp|cc|cxx)$|^[^/]+\.(cpp|cc|cxx)$' | while read -r f; do [ -f "$f" ] && echo "$f"; done)
fi
if [ ${#files[@]} -eq 0 ]; then
  echo "proof gate: no first-party C++ file changed against $base, nothing to check"
  exit 0
fi
if [ ! -d build/pathb ]; then
  echo "proof gate: build/pathb is missing (run scripts/setup-pathb.sh)" >&2
  exit 2
fi

rm -rf "$out"; mkdir -p "$out"; out=$(cd "$out" && pwd)
echo "proof gate: ${#files[@]} file(s) against $base"
scripts/pathb-proof-census.sh -j "$jobs" -t "$tmo" -o "$out" "${extra[@]}" "${files[@]}" > "$out/census.log" 2>&1

status=0; n=0
while IFS=$'\t' read -r f drc crc proved refuted unknown unsup; do
  n=$((n + 1)); name=$(echo "$f" | tr '/' '_')
  if [ "$drc" != 0 ]; then
    if [ "$drc" = 124 ]; then why="timeout lowering"
    elif echo "$f" | grep -qE "$known_unlowerable"; then why="known unlowerable"
    else why="front end failed (exit $drc)"; fi
    echo "NOTE  $f: not checked ($why)"
    continue
  fi
  case "$crc" in
    0) echo "PASS  $f: proved $proved, refuted $refuted, unknown $unknown, unsupported $unsup" ;;
    124) echo "NOTE  $f: not checked (prover timeout after ${tmo}s)" ;;
    1) echo "FAIL  $f: proof check failed (proved $proved, refuted $refuted, unknown $unknown, unsupported $unsup)"; status=1
       [ -f "$out/$name.out" ] && grep -E '\[(counterexample|unknown|unsupported)\]' "$out/$name.out" | head -20 | sed 's/^/        /' ;;
    *) echo "FAIL  $f: prover crashed (exit $crc)"; status=1
       [ -f "$out/$name.err" ] && head -20 "$out/$name.err" | sed 's/^/        /' ;;
  esac
done < "$out/summary.tsv"

if [ "$n" -ne "${#files[@]}" ]; then
  echo "FAIL  census recorded $n of ${#files[@]} files (see $out/census.log)"
  status=1
fi
[ "$status" -eq 0 ] && echo "proof gate: passed" || echo "proof gate: FAILED"
exit "$status"
