#!/usr/bin/env bash
# Census of the Path B borrow checker over first-party C++ (docs/notes/pathb-borrowck.md, "Broad census").
# Each file is lowered (NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir), checked function by function in the gate
# view (--emitted-only, --heap-use, every --effects file, --infer-loan-ends --infer-summaries) and its IR is deleted at once,
# so the disk stays small. What would break a build under a default borrow checker is an ERROR (a function reported
# with a lifetime error; the file's gate exit is 1); a refusal (exit 3) only skips a function.
# Usage: scripts/pathb-borrowck-census.sh [-w] [-j JOBS] [-t SECONDS] [-o OUTDIR] [-l LISTFILE] [FILE.cpp...]
#   default files: git ls-files lib/ tools/ src/ and top-level *.cpp/*.cc (not 3rd/, tests/, build/, .claude/)
#   -w: check each file a second time as the driver's -fborrowck does (--assume-calls --lenient-init: a call without a contract is
#       opaque and the rest of its function is checked); what that reports goes to OUTDIR/NAME.warn and changes no count
#   default -j 4, -t 900 (per step: dump, check), -o build/borrowck-census
# Output: OUTDIR/summary.tsv, one line per file:
#   file  dump_rc  check_rc  inferred  checked  refused  errors      (rc 124 = timeout, dump_rc != 0 = skipped)
# plus OUTDIR/NAME.err (the FNREFUSED/FNERROR lines, tab separated) for each file, and OUTDIR/totals.txt.
# CENSUS_INC (env): the -I flags added to every dump. CENSUS_CACHE (env): a directory for the checker's --cache.
# check_rc other than 0, 1, 3 is a crash of the checker (NAME.err has the backtrace).
set -u
cd "$(dirname "$0")/.."
jobs=4; tmo=900; out=build/borrowck-census; list=""; export CENSUS_WARN=; export CENSUS_CACHE="${CENSUS_CACHE:-}"
while getopts "wj:t:o:l:" o; do case $o in w) CENSUS_WARN=1;; j) jobs=$OPTARG;; t) tmo=$OPTARG;; o) out=$OPTARG;; l) list=$OPTARG;; *) exit 2;; esac; done
shift $((OPTIND-1))
mkdir -p "$out"; out=$(cd "$out" && pwd)
if [ $# -gt 0 ]; then printf '%s\n' "$@" > "$out/files.txt"
elif [ -n "$list" ]; then cp "$list" "$out/files.txt"
else git ls-files | grep -E '^(lib|tools|src)/.*\.(cpp|cc)$|^[^/]+\.(cpp|cc)$' > "$out/files.txt"; fi
: > "$out/summary.tsv"
one() {
  f=$1; out=$2; tmo=$3; n=$(echo "$f" | tr '/' '_'); ir="$out/$n.ir"
  inc="$CENSUS_INC $(extra_inc "$f")"
  timeout "$tmo" env NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir $inc "$f" > "$ir" 2> "$out/$n.dump.err"; drc=$?
  # the front end's constexpr interpreter crashes (NULL dereference, signal 11) on some large container initializers under
  # C++20 and later; pathb-dump says so. Lower again with its constexpr call depth limit at 1: the interpreter then does not
  # fold them and they stay dynamic initializers, which is what the borrow facts want anyway (docs/notes/pathb-borrowck.md,
  # "Front-end crashes"). A file that still fails (std::tuple needs a deeper limit) is recorded as not dumped.
  if [ $drc -ne 0 ] && grep -q 'front end crashed' "$out/$n.dump.err"; then
    timeout "$tmo" env NFCXX_PATHB_BORROW=1 scripts/pathb-dump.rb --ir --max_depth_constexpr_call=1 $inc "$f" > "$ir" 2> "$out/$n.dump.err"; drc=$?
  fi
  if [ $drc -ne 0 ]; then rm -f "$ir"; printf '%s\t%s\t-\t0\t0\t0\t0\n' "$f" "$drc" >> "$out/summary.tsv"; return; fi
  set -- --infer-loan-ends --infer-summaries \
    --effects scripts/pathb-runtime.effects --effects scripts/pathb-libc.effects --effects scripts/pathb-string.effects \
    --effects scripts/pathb-heap.effects --effects scripts/pathb-containers.effects --effects scripts/pathb-stdlib.effects \
    --effects scripts/pathb-stdio.effects --effects scripts/pathb-sqlite.effects --heap-use --emitted-only "$ir"
  # CENSUS_CACHE=DIR: keep the results of searches and checks there (the checker's --cache, "Kept results" in the note). A second
  # census over the same files then runs few searches; the directory belongs to one version of the checker and its effects files.
  [ -z "$CENSUS_CACHE" ] || { mkdir -p "$CENSUS_CACHE"; set -- --cache "$CENSUS_CACHE" "$@"; }   # (the checker keeps nothing in a directory that is not there)
  timeout "$tmo" scripts/mrb.rb scripts/pathb-borrowck.rb --per-function "$@" > "$out/$n.out" 2> "$out/$n.err"; crc=$?
  if [ -n "$CENSUS_WARN" ]; then
    timeout "$tmo" scripts/mrb.rb scripts/pathb-borrowck.rb --assume-calls --lenient-init --effects scripts/pathb-optional.effects "$@" > "$out/$n.warn" 2> /dev/null; wrc=$?
    # (exit 1 is errors found; the text is kept only then)
    if [ $wrc = 1 ]; then sed -i '/^inferred:/d; /^$/d' "$out/$n.warn"; else rm -f "$out/$n.warn"; fi
  fi
  rm -f "$ir"
  inf=$(grep -c '^inferred:' "$out/$n.out"); rm -f "$out/$n.out"
  ok=$(grep -c '^FNDONE' "$out/$n.err"); ref=$(grep -c '^FNREFUSED' "$out/$n.err"); er=$(grep -c '^FNERROR' "$out/$n.err")
  grep -v '^FNDONE' "$out/$n.err" > "$out/$n.fn"; case $crc in 0|1|3) mv "$out/$n.fn" "$out/$n.err";; *) rm -f "$out/$n.fn";; esac
  printf '%s\t%s\t%s\t%s\t%s\t%s\t%s\n' "$f" "$drc" "$crc" "$inf" "$ok" "$ref" "$er" >> "$out/summary.tsv"
}
# include directories first-party files need beyond their own (CENSUS_INC overrides); files that need third-party
# headers not in the checkout (lua, quickjs, QObject, aie_api, fused-gemm.hpp) do not dump: recorded, skipped
export CENSUS_INC="${CENSUS_INC:--Ilib/ast -Ilib/ast/rb -Ilib/ast/cmake -Ilib/ast/nix -Itests/mrbbc/runtime -Itests/mrbbc/runtime/mruby_compat}"
# the include directories one file needs beyond CENSUS_INC: headers of this checkout that the real build gets from its own
# flags, and the test stubs of the vendor SDKs it has none of (Hexagon SDK's remote.h, AXCL's axcl.h)
extra_inc() {
  case $1 in
    lib/poly/nfcpoly_php.cpp) echo "-Itools/phpfe/runtime";;
    lib/poly/nfcpoly_js.cpp|tools/nfcast-js-aot/*) echo "-Ilib/ast/js";;
    tools/edg-tidy/ext/*) echo "-Itools/edg-tidy";;
    tools/battlesim/rpg2k_bench.cpp) echo "-DBATTLESIM_XORSHIFT32";;   # the generator the benchmark's build picks
    lib/poly/nfcpoly_python.cpp) python3 -c 'import sysconfig; print("-I" + sysconfig.get_paths()["include"])' 2>/dev/null;;
    tools/onnx-remote-workers/hexagon/*) echo "-I3rd/onnx-remote-transport -Itools/onnx-remote-workers/hexagon/test/stub";;
    tools/mrbbc/mrb_lower.cpp) echo "--pending_instantiations=200";;   # a std::tuple of 64+ lambdas (std::tie): EDG's default is 64
    tools/onnx-remote-workers/axcl/*) echo "-I3rd/onnx-remote-transport -Itools/onnx-remote-workers/axcl/test/axcl_stub";;
  esac
}
export -f one extra_inc
# smallest files first
xargs -a "$out/files.txt" -d '\n' wc -c 2>/dev/null | grep -v ' total$' | sort -n | awk '{print $2}' \
  | xargs -d '\n' -P "$jobs" -I{} bash -c 'one "$@"' _ {} "$out" "$tmo"
awk -F'\t' '{n++; if($2!=0)sk++; else {c[$3]++; i+=$4; k+=$5; r+=$6; e+=$7}} END{printf "files %d, not dumped %d, check rc 0:%d 1:%d 3:%d 124:%d; inferred %d, checked %d, refused %d, errors %d\n", n, sk, c[0], c[1], c[3], c[124], i, k, r, e}' "$out/summary.tsv" | tee "$out/totals.txt"
