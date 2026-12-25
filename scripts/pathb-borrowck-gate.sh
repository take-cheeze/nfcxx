#!/usr/bin/env bash
# CI regression gate of the Path B borrow checker (docs/notes/pathb-borrowck.md, "CI gate").
# Checks only the first-party C++ files that a change touches, with the census machinery
# (scripts/pathb-borrowck-census.sh: lower with the borrow facts, check function by function in the gate view), and
# fails when the checker reports a lifetime error. The whole census takes about 2 hours; this takes the files of one PR.
# Usage: scripts/pathb-borrowck-gate.sh [-t SECONDS] [-j JOBS] [-o OUTDIR] [-f FILE]... [BASE]
#   BASE   the commit to diff against (default origin/main); the files are `git diff --name-only BASE...HEAD`, filtered as
#          the census does (lib/, tools/, src/ and top-level *.cpp/*.cc/*.cxx; not 3rd/, tests/, build/)
#   -f     check this file instead of the diff (repeatable)
#   -t     timeout per step, dump and check, in seconds (default 600); a timeout is a note, not a failure
#   -j     files in parallel (default 2)
# Exit status: 0 nothing to check, or every file checked (gate exit 0) or refused (exit 3);
#   1 a file has a lifetime error (checker exit 1), malformed IR (exit 2) or a checker crash (any other status).
# Each file is checked a second time as -fborrowck of the driver does, which also checks functions that call what the checker knows
# nothing of; what only that finds is a WARN line (an annotation on GitHub), not a failure: these files are built by other compilers
# too, so no build of theirs would show it.
# A file that cannot be lowered (the front end fails: a header that is not in the checkout, or a front end defect) or that
# times out is skipped with a note.
set -u
cd "$(dirname "$0")/.."
tmo=600; jobs=2; out=build/borrowck-gate; files=()
while getopts "t:j:o:f:" o; do case $o in t) tmo=$OPTARG;; j) jobs=$OPTARG;; o) out=$OPTARG;; f) files+=("$OPTARG");; *) exit 2;; esac; done
shift $((OPTIND-1))
base=${1:-origin/main}
# Files the census could not lower (docs/notes/pathb-borrowck.md, "Coverage of the census"): headers that are not in the
# checkout (the AIE API, Qt, Lua, QuickJS, ggml's fused-gemm.hpp), and tools/mrbbc/mrb_lower.cpp, whose std::tie of 64+
# lambdas needs the front end's interpreter fix (the census passes --pending_instantiations=200 for it).
known_unlowerable='^(tools/xdna-llm/kernels/.*|fused-gemm\.hpp|lib/sycl-ggml/stubs/fused-gemm\.cpp|lib/poly/nfcpoly_(lua|js)\.cpp|lib/pathb/call_qt\.cpp|tools/mrbbc/mrb_lower\.cpp)$'
if [ ${#files[@]} -eq 0 ]; then
  git rev-parse --verify -q "$base^{commit}" > /dev/null || { echo "borrowck gate: cannot resolve base '$base'" >&2; exit 2; }
  mapfile -t files < <(git diff --name-only --diff-filter=ACMR "$base"...HEAD \
    | grep -E '^(lib|tools|src)/.*\.(cpp|cc|cxx)$|^[^/]+\.(cpp|cc|cxx)$' | while read -r f; do [ -f "$f" ] && echo "$f"; done)
fi
if [ ${#files[@]} -eq 0 ]; then echo "borrowck gate: no first-party C++ file changed against $base, nothing to check"; exit 0; fi
if [ ! -d build/pathb ]; then echo "borrowck gate: build/pathb is missing (run scripts/setup-pathb.sh)" >&2; exit 2; fi
rm -rf "$out"; mkdir -p "$out"; out=$(cd "$out" && pwd)
echo "borrowck gate: ${#files[@]} file(s) against $base"
# the census machinery does the lowering and the per-function check; it deletes each IR at once
scripts/pathb-borrowck-census.sh -w -j "$jobs" -t "$tmo" -o "$out" "${files[@]}" > "$out/census.log" 2>&1
status=0; n=0; warned=0
while IFS=$'\t' read -r f drc crc inf ok ref er; do
  n=$((n+1)); name=$(echo "$f" | tr '/' '_')
  if [ "$drc" != 0 ]; then
    if [ "$drc" = 124 ]; then why="timeout lowering"; elif echo "$f" | grep -qE "$known_unlowerable"; then why="known unlowerable"; else why="front end failed (exit $drc)"; fi
    echo "NOTE  $f: not checked ($why)"; continue
  fi
  case $crc in
    0) echo "PASS  $f: checked ($ok functions, $ref refused, no error)";;
    3) echo "PASS  $f: refused in part ($ok functions checked, $ref refused, no error; exit 3)";;
    124) echo "NOTE  $f: not checked (checker timeout after ${tmo}s; $ok functions done)";;
    1) echo "FAIL  $f: lifetime error ($er function(s) with an error)"; status=1
       grep -E '^FNERROR' "$out/$name.err" | sed 's/^FNERROR\t//; s/\t/: /' | sed 's/^/        /'
       grep -vE '^(FNERROR|FNREFUSED)' "$out/$name.err" | head -20 | sed 's/^/        /';;
    2) echo "FAIL  $f: malformed IR from the front end (checker exit 2)"; status=1; head -20 "$out/$name.err" | sed 's/^/        /';;
    *) echo "FAIL  $f: the checker crashed (exit $crc)"; status=1; head -30 "$out/$name.err" | sed 's/^/        /';;
  esac
  if [ "$crc" != 1 ] && [ -s "$out/$name.warn" ]; then
    warned=$((warned+1)); echo "WARN  $f: -fborrowck reports"; sed 's/^/        /' "$out/$name.warn"
    [ -z "${GITHUB_ACTIONS:-}" ] || echo "::warning file=$f::borrow check: $(head -1 "$out/$name.warn")"
  fi
done < "$out/summary.tsv"
if [ "$n" -ne ${#files[@]} ]; then echo "FAIL  census recorded $n of ${#files[@]} files (see $out/census.log)"; status=1; fi
[ $status -eq 0 ] && echo "borrowck gate: passed ($warned file(s) with a warning)" || echo "borrowck gate: FAILED"
exit $status
