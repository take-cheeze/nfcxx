#!/usr/bin/env bash
# Every suite of the Rust route: the monomir back end (scripts/mrustc-monomir.sh) and the borrow checker, JOBS at a time (default: the number of
# processors, at most four): the mrustc job of .github/workflows/ci.yml. A suite's output is printed when it fails.
#   tests/mrustc/run-all.sh [NAME...]     only the suites named (run-cache, check-loops, ...)
# Needs scripts/setup-mrustc.sh, scripts/setup-qbe.sh, rustc (run-object-cache.py compares with it) and the compiled
# helpers: bundle exec ruby scripts/setup-mrbbc-scripts.rb --script=pathb-ssa-build --script=monomir-to-pathb.
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"
unset NFCXX_CACHE NFCXX_CACHE_LOG
# A suite takes a slower path, or checks less, where one of these is missing: here that is an error.
missing=0
need() { [ -x "$1" ] || { echo "run-all: no $1; run $2" >&2; missing=1; }; }
need build/mrustc/src/bin/mrustc scripts/setup-mrustc.sh
need build/mrustc/src/bin/mrustc-snapshot scripts/setup-mrustc-session.sh
need build/mrustc/src/bin/mrustc-session scripts/setup-mrustc-session.sh
need build/qbe/qbe scripts/setup-qbe.sh
. scripts/nfcxx-mrbbc-fresh.sh
for helper in pathb-ssa-build monomir-to-pathb; do
  nfcxx_mrbbc_fresh "$root" "$root/build/mrbbc-scripts/$helper" ||
    { echo "run-all: no fresh $helper; run scripts/setup-mrbbc-scripts.rb --script=$helper" >&2; missing=1; }
done
command -v rustc >/dev/null || { echo "run-all: no rustc" >&2; missing=1; }
[ $missing = 0 ] || exit 1

# The longest first.
suites=(
  "borrow tests/mrustc-borrow/run.sh"
  "run-asm-cache tests/mrustc/run-asm-cache.sh --half=0"
  "run-asm-cache-1 tests/mrustc/run-asm-cache.sh --half=1"
  "run-parts tests/mrustc/run-parts.sh"
  "run-monomir-session env MONOMIR_MEMO_CHECK=1 PATHB_READ_MEMO_CHECK=1 tests/mrustc/run-monomir.sh --session"
  "run-monomir tests/mrustc/run-monomir.sh"
  "run-monomir-shared tests/mrustc/run-monomir.sh --shared"
  "run-shared tests/mrustc/run-shared.sh"
  "run-seed tests/mrustc/run-seed.sh"
  "run-cache tests/mrustc/run-cache.sh"
  "run-relink tests/mrustc/run-relink.sh"
  "run-snapshot tests/mrustc/run-snapshot.sh"
  "run-instances tests/mrustc/run-instances.sh"
  "run-session python3 tests/mrustc/run-session.py --trials 3"
  "run-session-crates python3 tests/mrustc/run-session-crates.py"
  "setup-mrustc bash tests/rb-migration/setup-fetch/setup-mrustc/run.sh"
  "run-object-cache python3 tests/mrustc/run-object-cache.py"
)
for check in tests/mrustc/check-*.rb; do suites+=("$(basename "$check" .rb) ruby $check"); done
if [ $# -gt 0 ]; then
  picked=()
  for name in "$@"; do
    found=0
    for suite in "${suites[@]}"; do [ "${suite%% *}" != "$name" ] || { picked+=("$suite"); found=1; }; done
    [ $found = 1 ] || { echo "run-all: no suite $name" >&2; exit 2; }
  done
  suites=("${picked[@]}")
fi

logs=$(mktemp -d); trap 'rm -rf "$logs" "$logs.asm"' EXIT
export logs
export NFCXX_ASM_SHARED=$logs.asm   # (one store for the suites that say nothing of it, and none of an earlier run's)
one() {
  local name=${1%% *} start=$SECONDS status=0
  # shellcheck disable=SC2086
  ${1#* } >"$logs/$name" 2>&1 </dev/null || status=$?
  if [ $status = 0 ]; then
    echo "ok   $name $((SECONDS - start))s: $(tail -1 "$logs/$name" | cut -c1-140)"
  else
    { echo "FAIL $name (exit $status, $((SECONDS - start))s)"; tail -60 "$logs/$name" | cut -c1-400 | sed 's/^/     /'; } >"$logs/$name.out"
    cat "$logs/$name.out"
    touch "$logs/$name.failed"
  fi
}
export -f one
jobs=${JOBS:-$(nproc 2>/dev/null || echo 2)}
[ "$jobs" -le 4 ] || [ -n "${JOBS:-}" ] || jobs=4
printf '%s\0' "${suites[@]}" | xargs -0 -n1 -P"$jobs" bash -c 'one "$1"' _
failed=("$logs"/*.failed)
[ -e "${failed[0]}" ] || failed=()
echo "mrustc: ${#suites[@]} suites, ${#failed[@]} failed"
[ ${#failed[@]} = 0 ]
