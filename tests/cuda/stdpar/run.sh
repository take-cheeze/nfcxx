#!/usr/bin/env bash
# std::execution::par_unseq on the GPU (scripts/stdpar-build.rb): the results on the host and, with a GPU whose kernels read
# pageable memory, on the device. Without one the GPU check is skipped: the build, device pass and PTX included, still runs.
cd "$(dirname "$0")" || exit 1
root=$(cd ../../.. && pwd)
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
fail=0
"$root/scripts/stdpar-build.rb" --keep-ir algo.cpp -o "$out/algo" > "$out/build.log" 2>&1 || { grep -v '^$' "$out/build.log" | tail -20; echo "FAIL stdpar build"; exit 1; }
echo "ok stdpar build"
ptxas=${NFCXX_PTXAS:-${CUDA_HOME:-/usr/local/cuda}/bin/ptxas}
if [ -x "$ptxas" ]; then
  if "$ptxas" -arch=sm_75 "$out/algo.stdpar/device.ptx" -o "$out/algo.cubin" > "$out/ptxas.log" 2>&1; then echo "ok stdpar ptxas"
  else echo "FAIL stdpar ptxas: $(head -3 "$out/ptxas.log")"; fail=1; fi
else echo "SKIP: stdpar ptxas: no ptxas"; fi
got=$(NFCXX_STDPAR=0 "$out/algo" 2>&1)
if [ "$got" = "stdpar algo: 0 wrong" ]; then echo "ok stdpar on the host"; else echo "FAIL stdpar on the host: $got"; fail=1; fi
got=$(NFCXX_STDPAR_TRACE=1 timeout 120 "$out/algo" 2> "$out/trace")
if grep -q "stdpar: gpu" "$out/trace"; then
  if [ "$got" = "stdpar algo: 0 wrong" ] && ! grep -q "stdpar: host" "$out/trace"; then echo "ok stdpar on the GPU ($(grep -c "stdpar: gpu" "$out/trace") kernels)"
  else echo "FAIL stdpar on the GPU: $got $(grep -m3 -v "stdpar: gpu" "$out/trace")"; fail=1; fi
elif command -v nvidia-smi > /dev/null && nvidia-smi -q 2> /dev/null | grep -qE "Addressing Mode *: (HMM|ATS)"; then
  echo "FAIL stdpar did not use the GPU: $got $(head -3 "$out/trace")"; fail=1
else echo "SKIP: stdpar on the GPU: none that reads pageable memory"; fi
for t in refuse_global:hits refuse_init:scale; do
  src=${t%:*}
  "$root/scripts/stdpar-build.rb" $src.cpp -o "$out/$src" > "$out/$src.log" 2>&1
  st=$?
  if [ $st = 3 ] && grep -q "refused: .*${t#*:}" "$out/$src.log"; then echo "ok stdpar $src"
  else echo "FAIL stdpar $src: status $st $(tail -3 "$out/$src.log")"; fail=1; fi
done
if "$root/scripts/stdpar-build.rb" -c tu_other.cpp -o "$out/other.o" > "$out/tu.log" 2>&1 &&
   "$root/scripts/stdpar-build.rb" tu_main.cpp "$out/other.o" -o "$out/tu" >> "$out/tu.log" 2>&1; then
  got=$(timeout 120 "$out/tu" 2>&1)
  if [ "$got" = "stdpar units: 0 wrong (1 2)" ]; then echo "ok stdpar two units"; else echo "FAIL stdpar two units: $got"; fail=1; fi
else echo "FAIL stdpar two units build: $(tail -3 "$out/tu.log")"; fail=1; fi
got=$(NFCXX_STDPAR_MANAGED=0 timeout 120 "$out/algo" 2>&1)
if [ "$got" = "stdpar algo: 0 wrong" ]; then echo "ok stdpar without managed memory"; else echo "FAIL stdpar without managed memory: $got"; fail=1; fi
# --fallback (what scripts/stdpar-cxx passes): the loop the device cannot take runs on the host
if "$root/scripts/stdpar-build.rb" --fallback refuse_global.cpp -o "$out/fallback" > "$out/fallback.log" 2>&1 &&
   grep -q "on the host: .*hits" "$out/fallback.log" && NFCXX_STDPAR_TRACE=1 timeout 120 "$out/fallback" 2> "$out/trace2" &&
   grep -q "stdpar: host" "$out/trace2"; then echo "ok stdpar fallback"
else echo "FAIL stdpar fallback: $(tail -3 "$out/fallback.log")"; fail=1; fi
# stdexec's bulk on nfcxx_stdexec::device_scheduler (lib/stdpar/nfcxx_stdexec.hpp), with NFCXX_STDEXEC_INCLUDE=stdexec's include directory
if [ -n "${NFCXX_STDEXEC_INCLUDE:-}" ]; then
  if "$root/scripts/stdpar-build.rb" -std=c++20 -I"$NFCXX_STDEXEC_INCLUDE" exec.cpp -o "$out/exec" > "$out/exec.log" 2>&1; then
    got=$(NFCXX_STDPAR_TRACE=1 timeout 120 "$out/exec" 2> "$out/trace3")
    if [ "$got" = "stdpar exec: 0 wrong" ]; then echo "ok stdpar stdexec ($(grep -c "stdpar: gpu" "$out/trace3") loops on the GPU, $(grep -c "stdpar: host" "$out/trace3") on the host)"
    else echo "FAIL stdpar stdexec: $got"; fail=1; fi
  else grep -v '^$' "$out/exec.log" | tail -5; echo "FAIL stdpar stdexec build"; fail=1; fi
else echo "SKIP: stdpar stdexec: needs NFCXX_STDEXEC_INCLUDE"; fi
exit $fail
