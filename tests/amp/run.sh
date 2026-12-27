#!/usr/bin/env bash
# C++ AMP tests (lib/amp/include/amp.h, docs/notes/amp.md). Each program prints "NAME ok".
#   host path    scripts/sycl-build.rb --amp --cpu with g++, and with nfcxx when it is built.
#   Vulkan path  --backend=vulkan with nfcxx (lavapipe will do). Skips when nfcxx, spirv-val, the loader or a device is
#                missing.
set -uo pipefail
cd "$(dirname "$0")"
root=$(cd ../.. && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
fail=0
tests=(saxpy views array_atomics tiles)
have_nfcxx=0
[ -x "$root/build/edg/bin/eccp" ] && have_nfcxx=1

# run LABEL NAME BUILD-ARGS...
run() {
  local label=$1 t=$2; shift 2
  local bin="$out/$label.$t"
  if ! "$root/scripts/sycl-build.rb" --amp "$@" "$t.cpp" -o "$bin" > "$bin.log" 2>&1; then
    echo "$label $t: FAIL (build)"; grep -v prelinker "$bin.log" | head -5; fail=1; return
  fi
  "$bin" > "$bin.out" 2> "$bin.err"; local rc=$?
  if [ $rc = 70 ] && grep -q "Vulkan runtime" "$bin.err"; then echo "SKIP: $label: no usable Vulkan device"; return 70; fi
  if [ $rc = 0 ] && [ "$(tail -1 "$bin.out")" = "$t ok" ]; then
    echo "$label $t: ok"
  else
    echo "$label $t: FAIL (exit $rc)"; cat "$bin.err" "$bin.out" | tail -5; fail=1
  fi
}

for t in "${tests[@]}"; do
  run "host-g++  " "$t" --cpu --cxx=g++ -DAMP_CPU
  [ $have_nfcxx = 1 ] && run "host-nfcxx" "$t" --cpu --cxx="$root/nfcxx" -DAMP_CPU
done

if [ $have_nfcxx = 1 ] && command -v spirv-val >/dev/null && ldconfig -p 2>/dev/null | grep libvulkan >/dev/null; then
  for t in "${tests[@]}"; do
    run "vulkan    " "$t" --backend=vulkan --cxx="$root/nfcxx" || break
  done
else
  echo "SKIP: vulkan: needs nfcxx, spirv-val and the Vulkan loader"
fi
exit $fail
