#!/bin/bash
# Runs the driver's golden and unit suites (tests/driver-*, tests/nfcxx-*, and tests/nfcxx), several at a time, and prints one line
# per suite and the log of each suite that failed. CI runs it (.github/ci-test-matrix.yml).
#   tests/driver-suites.sh [NAME...]    all of them, or tests/NAME only
#   JOBS=N                              how many run at a time (default: the number of CPUs)
# A suite is a directory's run.sh; a directory without one is named in the table below, so a new directory cannot be missed.
# tests/driver-mrbbc is left out: it checks the compiled helpers and has its own line in CI (the driver suites' leg).
set -u
cd "$(dirname "$0")/.." || exit 1
command_of() {  # command_of NAME: the suite's command, or nothing for a directory that holds only data
  case $1 in
    driver-backend) echo "ruby tests/driver-backend/run.rb" ;;
    driver-body) echo "bash tests/driver-body/tmp-root.sh" ;;
    nfcxx) echo "bash tests/nfcxx/run-test.sh" ;;
    nfcxx:loop-state) echo "bash tests/nfcxx/loop-state.sh" ;;
    nfcxx-cache|nfcxx-cache-io) echo data ;;   # the fixtures of driver-cache-args and driver-cache-handoff
    *) if [ -f "tests/$1/run.sh" ]; then echo "bash tests/$1/run.sh"; fi ;;
  esac
}
if [ $# -eq 0 ]; then
  set -- nfcxx nfcxx:loop-state
  for d in tests/driver-*/ tests/nfcxx-*/; do d=${d#tests/}; d=${d%/}; [ "$d" = driver-mrbbc ] || set -- "$@" "$d"; done
fi
logs=$(mktemp -d); trap 'rm -rf "$logs"' EXIT
run_one() {  # run_one NAME COMMAND...
  local name=$1 t=$SECONDS rc; shift
  "$@" > "$logs/$name.log" 2>&1; rc=$?
  if [ $rc = 0 ]; then echo "ok   $name ($((SECONDS - t)) s) $(tail -1 "$logs/$name.log" | cut -c1-100)"
  else echo "FAIL $name (status $rc)"; : > "$logs/$name.failed"; fi
}
bad=0; list=()
for name in "$@"; do
  c=$(command_of "$name")
  case $c in
    data) ;;
    "") echo "FAIL $name: no run.sh, and no command in tests/driver-suites.sh"; bad=1 ;;
    *) list+=("$name $c") ;;
  esac
done
[ ${#list[@]} -gt 0 ] || { echo "driver-suites: nothing to run"; exit 1; }
export logs; export -f run_one
printf '%s\n' "${list[@]}" | xargs -P "${JOBS:-$(nproc 2>/dev/null || echo 4)}" -L 1 bash -c 'run_one "$@"' _
for f in "$logs"/*.failed; do
  [ -e "$f" ] || continue
  bad=1; echo; echo "== $(basename "$f" .failed)"; tail -150 "${f%.failed}.log"
done
if [ $bad = 0 ]; then echo "driver-suites: ${#list[@]} suites passed"; else echo "driver-suites: failed"; fi
exit $bad
