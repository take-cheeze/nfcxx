#!/usr/bin/env bash
# Build dependencies from Cargo.lock with mrustc's minicargo and compile the program and
# reachable generics through Path B and QBE. Compare output with rustc's expected.txt.
# Requires scripts/setup-mrustc.sh and cargo vendor. --monomir is accepted for older callers.
#   tests/realworld/run_mrustc.sh [--monomir] [--edits] [case...]     (default: every case)
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
std=${MRUSTC_STD:-$root/build/mrustc/src/output-1.90.0}
mrustc=${MRUSTC:-$root/build/mrustc/src/bin/mrustc}
minicargo=${MINICARGO:-$(dirname "$mrustc")/minicargo}
# Keep dependencies built with incompatible HIR serialization formats apart.
std_id=$(git hash-object "$std/libstd.rlib.hir")
driver=mrustc-monomir
if [ "${1:-}" = --monomir ]; then shift; fi
edits=0
if [ "${1:-}" = --edits ]; then edits=1; shift; fi
cases=("$@")
[ ${#cases[@]} -gt 0 ] || cases=($(ls tests/realworld/mrustc))
pass=0; fail=0

for case in "${cases[@]}"; do
  src=$root/tests/realworld/mrustc/$case
  work=$root/build/mrustc/realworld/$case
  out=$work/out-$std_id
  pkg=$(sed -n 's/^name = "\(.*\)"/\1/p' "$src/Cargo.toml" | head -1)
  tag=$(sed -n 's/^version = "\(.*\)"/\1/p' "$src/Cargo.toml" | head -1 | tr . _)
  deps=$(sed -n '/^\[dependencies\]/,$p' "$src/Cargo.toml" | sed -n 's/^\([A-Za-z0-9_-]*\) = .*/\1/p')
  mkdir -p "$out"
  [ -d "$work/vendor" ] || (cd "$src" && cargo vendor --locked -q "$work/vendor" > /dev/null)
  # minicargo looks for core and the other std crates in its output directory, so the library output is copied there.
  [ -f "$out/libstd.rlib.o" ] || cp -r "$std/." "$out/"
  # minicargo writes mrustc's configuration dump into the working directory, so it runs in the build directory.
  if ! (cd "$work" && MRUSTC_TARGET_VER=1.90 "$minicargo" "$src" --vendor-dir "$work/vendor" --output-dir "$out" > "$work/minicargo.log" 2>&1); then
    tail -20 "$work/minicargo.log" >&2
    echo "FAIL $case: minicargo" ; fail=$((fail + 1)); continue
  fi
  externs=()
  for dep in $deps; do
    ext=${dep//-/_}
    externs+=(--extern "$ext=$(ls "$out/lib$ext"-*.rlib | head -1)")
  done
  flags=(--crate-name "${pkg//-/_}" --crate-type bin --crate-tag "$tag" "${externs[@]}" --cfg debug_assertions -O)
  if [ "$edits" = 1 ]; then
    if MRUSTC_STD="$out" python3 tests/mrustc/compare-crates.py "$src" "${flags[@]}"; then
      pass=$((pass + 1))
    else
      echo "FAIL $case: edits"; fail=$((fail + 1))
    fi
    continue
  fi
  if ! MRUSTC_STD="$out" "$root/scripts/$driver.sh" "$src/src/main.rs" -o "$work/$pkg" "${flags[@]}" \
      > "$work/nfcc.log" 2>&1; then
    tail -20 "$work/nfcc.log" >&2
    echo "FAIL $case: $driver" ; fail=$((fail + 1)); continue
  fi
  if got=$("$work/$pkg" 2>&1) && [ "$got" = "$(cat "$src/expected.txt")" ]; then
    echo "ok   $case ($(echo $deps | tr " " ",") through $driver)"; pass=$((pass + 1))
  else
    echo "FAIL $case: output differs from expected.txt"; fail=$((fail + 1))
  fi
done

echo "pass $pass fail $fail"
[ $fail -eq 0 ]
