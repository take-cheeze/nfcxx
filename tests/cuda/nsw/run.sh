#!/usr/bin/env bash
# Signed arithmetic that does not overflow in device code (NFCXX_CUDA_NSW, on by default; docs/notes/gpu.md "Element
# addresses as sums"): rows.cu gives the host's results with the marks and without them (NFCXX_CUDA_NSW=0), and with them
# its unrolled rows (r + c) * nb are 64-bit adds of the sign-extended nb in the PTX, which the build without them does not
# have. bounds.cu's out-of-range a[(t + 2) * n] still traps, and its in-range run gives the host's results. masked.cu's
# mask rows, each behind its own if in an unrolled loop, share one 64-bit base part with NFCXX_CUDA_HOIST_PARTS=1 (the
# default build makes it again in each branch), with the host's results both ways. frame.cu's local array lives in
# registers, so its kernel has no local depot (NFCXX_CUDA_DEAD_FRAME; =0 keeps it), with the host's results both ways. Needs
# CUDA_HOME and an NVIDIA GPU; skips (exit 0) when they are missing.
set -uo pipefail
cd "$(dirname "$0")"
root=$(cd ../../.. && pwd)
cuda=${CUDA_HOME:-/usr/local/cuda}
if [ ! -f "$cuda/include/cuda_runtime.h" ] || [ ! -e "$cuda/lib64/libcudart.so" ] || ! command -v nvidia-smi >/dev/null; then
  echo "SKIP: cuda nsw: needs cuda_runtime.h, libcudart and nvidia-smi (CUDA_HOME)"; exit 0
fi
fail=0
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
export TMPDIR=$out
export NFCXX_BACKEND=${NFCXX_BACKEND:-gcc}   # the CUDA runtime headers do not compile on the qbe backend
export LD_LIBRARY_PATH="$cuda/lib64:/usr/lib/x86_64-linux-gnu"
build() {  # build SRC TAG [ENV...]: OUT/TAG, the device PTX in OUT/TAG.ptx
  local src=$1 tag=$2; shift 2
  env "$@" NFCXX_CU_CACHE="$out/cu-$tag" "$root/nfcxx" -c -I"$cuda/include" "$src" -o "$out/$tag.o" > "$out/$tag.log" 2>&1 &&
    "$root/nfcxx" "$out/$tag.o" -L"$cuda/lib64" -lcudart -o "$out/$tag" >> "$out/$tag.log" 2>&1 &&
    cat "$out/cu-$tag"/cu/*/*.groups/*.ptx > "$out/$tag.ptx"
}
for v in on off; do
  e=(); [ $v = off ] && e=(NFCXX_CUDA_NSW=0)
  if build rows.cu "rows-$v" "${e[@]}" && run=$("$out/rows-$v") && [ "$run" = "rows: no error, 0 mismatches" ]; then
    echo "rows (nsw $v): $run"
  else
    echo "FAIL rows (nsw $v): ${run:-build failed}"; grep -m5 -E 'error|refused' "$out/rows-$v.log"; fail=1
  fi
done
# The rows after the first: the previous row's address plus nb sign-extended (cvt.s64.s32, then 64-bit adds of it)
adds() { local c; c=$(grep -oE 'cvt\.s64\.s32 %rd[0-9]+' "$1" | sed 's/cvt\.s64\.s32 //' | while read -r w; do grep -cE "add\.s64 %rd[0-9]+, %rd[0-9]+, $w;" "$1"; done | sort -n | tail -1); echo "${c:-0}"; }
on=$(adds "$out/rows-on.ptx"); off=$(adds "$out/rows-off.ptx")
if [ -f "$out/rows-on.ptx" ] && [ "$on" -ge 7 ] && [ "$off" -lt 7 ]; then
  echo "rows as 64-bit steps: ok ($on adds of nb with the marks, $off without)"
else
  echo "FAIL rows as 64-bit steps: $on adds of nb with the marks, $off without"; fail=1
fi
for v in on off; do
  e=(); [ $v = on ] && e=(NFCXX_CUDA_HOIST_PARTS=1)
  if build masked.cu "masked-$v" "${e[@]}" && run=$("$out/masked-$v") && [ "$run" = "masked: no error, 0 mismatches" ]; then
    echo "masked (hoist $v): $run"
  else
    echo "FAIL masked (hoist $v): ${run:-build failed}"; grep -m5 -E 'error|refused' "$out/masked-$v.log"; fail=1
  fi
done
# the row's part i * 4 (mul.wide.s32 by 4): made once with the hoist, once per copy (8) without it
parts() { grep -cE 'mul\.wide\.s32 %rd[0-9]+, %r[0-9]+, 4;' "$1" || true; }
on=$(parts "$out/masked-on.ptx"); off=$(parts "$out/masked-off.ptx")
if [ -f "$out/masked-on.ptx" ] && [ "$((off - on))" -ge 7 ]; then
  echo "mask rows share their base: ok ($on parts by 4 with the hoist, $off without)"
else
  echo "FAIL mask rows share their base: $on parts by 4 with the hoist, $off without"; fail=1
fi
for v in on off; do
  e=(); [ $v = off ] && e=(NFCXX_CUDA_DEAD_FRAME=0)
  if build frame.cu "frame-$v" "${e[@]}" && run=$("$out/frame-$v") && [ "$run" = "frame: no error, 0 mismatches" ]; then
    echo "frame (dead frame $v): $run"
  else
    echo "FAIL frame (dead frame $v): ${run:-build failed}"; grep -m5 -E 'error|refused' "$out/frame-$v.log"; fail=1
  fi
done
on=$(grep -c '__local_depot' "$out/frame-on.ptx" || true); off=$(grep -c '__local_depot' "$out/frame-off.ptx" || true)
if [ -f "$out/frame-on.ptx" ] && [ "$on" = 0 ] && [ "$off" -gt 0 ]; then
  echo "dead frame dropped: ok ($on depot lines, $off with NFCXX_CUDA_DEAD_FRAME=0)"
else
  echo "FAIL dead frame dropped: $on depot lines, $off with NFCXX_CUDA_DEAD_FRAME=0"; fail=1
fi
if build bounds.cu bounds && run=$("$out/bounds" 0) && [ "$run" = "bounds n=0: no error, 0 mismatches" ] &&
   run1=$("$out/bounds" 1 2>&1) && [[ "$run1" == "bounds n=1: unspecified launch failure"* ]]; then
  echo "bounds: $run; $run1"
else
  echo "FAIL bounds: ${run:-build failed}; ${run1:-}"; fail=1
fi
exit $fail
