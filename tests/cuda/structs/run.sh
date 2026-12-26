#!/usr/bin/env bash
# Small structs of device code live in registers (docs/notes/pathb-ir-passes.md, "Device units"): structs.cu's kernels give
# the host's results, and those named k_by_* have no stack frame (.local) in the PTX. Needs CUDA_HOME, and an NVIDIA GPU for
# the results; without them it skips (exit 0), or checks the PTX alone.
set -uo pipefail
cd "$(dirname "$0")"
root=$(cd ../../.. && pwd)
cuda=${CUDA_HOME:-/usr/local/cuda}
if [ ! -f "$cuda/include/cuda_runtime.h" ]; then echo "SKIP: cuda structs: needs cuda_runtime.h (CUDA_HOME)"; exit 0; fi
fail=0
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
export TMPDIR=$out NFCXX_BACKEND=${NFCXX_BACKEND:-gcc} NFCXX_CU_CACHE=$out/cu
export LD_LIBRARY_PATH="$cuda/lib64:/usr/lib/x86_64-linux-gnu"
if ! "$root/nfcxx" -O3 -c -I"$cuda/include" structs.cu -o "$out/structs.o" > "$out/log" 2>&1; then
  echo "FAIL structs: build"; grep -m5 -E 'error|refused' "$out/log"; exit 1
fi
cat "$out"/cu/cu/*/*.groups/*.ptx > "$out/all.ptx"
frames=$(awk '/\.entry/ { match($0, /k_[a-z_]*/); k = substr($0, RSTART, RLENGTH) } /\.local/ && k ~ /^k_by_/ { print k }' "$out/all.ptx" | sort -u | xargs)
n=$(grep -c '\.entry' "$out/all.ptx")
if [ "$n" = 26 ] && [ -z "$frames" ]; then echo "structs in registers: ok"; else echo "FAIL structs in registers: $n kernels, a frame in: $frames"; fail=1; fi
# by_steps tests no low bit of its counter: the one mask left is of the loop's trip count (it is unrolled twice)
masks=$(awk '/\.entry/ { p = index($0, "k_by_steps") > 0 } p' "$out/all.ptx" | grep -c 'and\.b32')
if [ "$masks" -le 1 ]; then echo "low bits of a counter: ok"; else echo "FAIL low bits of a counter: $masks masks"; fail=1; fi
# Every register that is read is written somewhere in its kernel (ptxas gives an undefined one any value, silently)
undef=$(awk '
  /\.entry/ { split("", def); split("", use); k = $0 }
  /^}/ { for (r in use) if (!(r in def)) print r " in " k }
  /^ +(@!?%p[0-9]+ )?[a-z]/ {
    l = $0; sub(/^ +/, "", l); if (l ~ /^@/) { g = l; sub(/^@!?/, "", g); sub(/ .*/, "", g); use[g] = 1; sub(/^@[^ ]+ /, "", l) }
    op = l; sub(/ .*/, "", op); a = substr(l, length(op) + 2); first = op !~ /^(st|bra|call|trap|ret)/
    if (first) { d = a; if (d ~ /^\{/) sub(/\}.*/, "", d); else sub(/,.*/, "", d)
      a = substr(a, length(d) + 1); while (match(d, /%[a-z]+[0-9]+/)) { def[substr(d, RSTART, RLENGTH)] = 1; d = substr(d, RSTART + RLENGTH) } }
    while (match(a, /%[a-z]+[0-9]+/)) { use[substr(a, RSTART, RLENGTH)] = 1; a = substr(a, RSTART + RLENGTH) }
  }' "$out/all.ptx" | head -n 3)
if [ -z "$undef" ]; then echo "every register read is written: ok"; else echo "FAIL a register is read and never written: $undef"; fail=1; fi
if [ ! -e "$cuda/lib64/libcudart.so" ] || ! command -v nvidia-smi > /dev/null; then echo "SKIP: structs' results: no GPU"; exit $fail; fi
if "$root/nfcxx" "$out/structs.o" -L"$cuda/lib64" -lcudart -o "$out/structs" >> "$out/log" 2>&1 && run=$("$out/structs"); then
  echo "$run"
else
  echo "FAIL structs' results: ${run:-link failed}"; fail=1
fi
exit $fail
