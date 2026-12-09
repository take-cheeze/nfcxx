#!/usr/bin/env bash
# llama.cpp's ggml with the CUDA backend through the nfcxx driver, linked into test-backend-ops (llama.cpp's
# per-op check of each backend against the CPU). Objects are kept in OUT and a file is compiled again only when its
# object is missing, so a second run only links. Compiles on the gcc backend, flags as llama.cpp's CMake gives them
# by default (FlashAttention: only f16-f16), the CPU backend with GGML_CPU_GENERIC (tests/llamacpp/run.sh).
# Usage: tests/llamacpp/cuda/build.sh [OUT_DIR]     (default: build/llcu); the program is OUT/test-backend-ops.
# Env: LLAMA (clone, default build/targets/llama.cpp), CUDA_HOME (default /usr/local/cuda), JOBS (default 2:
# ggml-cuda.cu alone takes about 7.5 GB). Skips (exit 0) without the clone or the CUDA headers.
# EXTRA_DEFS: more -D options for every source, e.g. the ones llama.cpp's CMake gives a release CUDA build, for a
# performance comparison against nvcc: "-DNDEBUG -DGGML_CUDA_USE_GRAPHS -DGGML_CUDA_PEER_MAX_BATCH_SIZE=128
# -DGGML_SCHED_MAX_COPIES=4". Objects are not rebuilt when it changes: use another OUT_DIR.
# NFCXX_CUDA_MAX_PTX_LINES defaults here to 2000000: llama.cpp's flash-attention instances inline to about 1.2M PTX lines
# in one kernel, which the 1000000 default refuses (the kernel does not split). Set it to override.
# NFCXX_CUDA_FAST_MATH defaults here to 1: llama.cpp's CMake compiles ggml-cuda with nvcc's -use_fast_math.
set -uo pipefail
export NFCXX_CUDA_MAX_PTX_LINES=${NFCXX_CUDA_MAX_PTX_LINES:-2000000}
export NFCXX_CUDA_FAST_MATH=${NFCXX_CUDA_FAST_MATH:-1}
root=$(cd "$(dirname "$0")/../../.." && pwd)
llama=${LLAMA:-$root/build/targets/llama.cpp}
cuda=${CUDA_HOME:-/usr/local/cuda}
out=${1:-$root/build/llcu}
if [ ! -f "$llama/ggml/src/ggml.c" ] || [ ! -f "$cuda/include/cuda_runtime.h" ]; then
  echo "SKIP: llama.cpp clone ($llama) or CUDA headers ($cuda) missing"; exit 0
fi
mkdir -p "$out/obj" "$out/gen" "$out/tmp"
export NFCXX_BACKEND=gcc TMPDIR=$out/tmp
# Older trees generate ggml-version.h from a template; newer ones pass GGML_VERSION and GGML_COMMIT to ggml-base (CMake).
ver_defs=""
if [ -f "$llama/ggml/src/ggml-version.h.in" ]; then
  sed 's/@GGML_VERSION@/0.0.0/; s/@GGML_BUILD_COMMIT@/test/' "$llama/ggml/src/ggml-version.h.in" > "$out/gen/ggml-version.h"
else
  v=$(sed -n 's/^set(GGML_VERSION_\(MAJOR\|MINOR\|PATCH\) \([0-9][0-9]*\)).*/\2/p' "$llama/ggml/CMakeLists.txt" | paste -sd. -)
  ver=${v:-0.0.0}
  ver_defs="-DGGML_VERSION=\"$ver\" -DGGML_COMMIT=\"$(git -C "$llama" rev-parse --short HEAD 2>/dev/null || echo test)\""
fi
fa=(); for k in q4_0 q4_1 q5_0 q5_1 q8_0 bf16 f16; do for v in q4_0 q4_1 q5_0 q5_1 q8_0 bf16 f16; do
  on=0; [ "$k-$v" = f16-f16 ] && on=1; fa+=("-DGGML_CUDA_FA_$(echo "${k}_${v}" | tr a-z A-Z)=$on"); done; done
inc="-I$llama/ggml/include -I$llama/ggml/src -I$llama/ggml/src/ggml-cpu -I$out/gen -D_GNU_SOURCE $ver_defs ${EXTRA_DEFS:-}"
export root out inc
export cuflags="-std=c++17 -DGGML_USE_CUDA ${fa[*]} -I$root/lib/cuda/host -I$cuda/include -I$cuda/include/cccl -I$llama/ggml/src/ggml-cuda"
export cpuflags="-DGGML_CPU_GENERIC"
export cpuxxflags="-DGGML_CPU_GENERIC -U__SSE__ -U__SSE2__ -U__SSE3__ -U__SSSE3__"

# One line per source: SOURCE<TAB>FLAGS-VARIABLE. The object name is the path under llama.cpp with / as __.
{
  for f in "$llama"/ggml/src/*.c; do printf '%s\t\n' "$f"; done
  for f in "$llama"/ggml/src/*.cpp; do printf '%s\tcxx\n' "$f"; done
  for f in "$llama"/ggml/src/ggml-cpu/*.c; do printf '%s\tcpuflags\n' "$f"; done
  for f in "$llama"/ggml/src/ggml-cpu/*.cpp "$llama"/ggml/src/ggml-cpu/tiled/*.cpp; do [ -e "$f" ] && printf '%s\tcpuxxflags\n' "$f"; done
  find "$llama/ggml/src/ggml-cuda" -name '*.cu' | sort | while read -r f; do printf '%s\tcuflags\n' "$f"; done
  printf '%s\tcxx\n' "$llama/tests/test-backend-ops.cpp"
} > "$out/sources"

# The core files are compiled with the backends they register (ggml-backend-reg.cpp: GGML_USE_CPU, GGML_USE_CUDA).
compile_one() {
  local f=$1 kind=$2 n flags
  n=$(echo "${f#"$LLAMA_ROOT"/}" | tr / _); o=$out/obj/$n.o
  [ -f "$o" ] && return 0
  case $kind in
    cxx) flags="-std=c++17 -DGGML_USE_CPU -DGGML_USE_CUDA" ;;
    cpuxxflags) flags="-std=c++17 $cpuxxflags" ;;
    '') flags="-DGGML_USE_CPU -DGGML_USE_CUDA" ;;
    *) flags=${!kind} ;;
  esac
  local start=$SECONDS
  # Straight to the object's name: the prelinker records it, and the link reads <stem>.ti and <stem>.ii beside it.
  # shellcheck disable=SC2086
  if timeout 4800 "$root/nfcxx" -c $inc $flags "$f" -o "$o" > "$out/obj/$n.log" 2>&1; then
    echo "ok   $((SECONDS - start))s ${f#"$LLAMA_ROOT"/}"
    printf '%s\t%s\n' "$((SECONDS - start))" "$f" >> "$times"
  else
    rm -f "$o"; echo "FAIL ${f#"$LLAMA_ROOT"/}: $(grep -m1 -E ' error|refused:|cannot open' "$out/obj/$n.log" | cut -c1-160)"
    return 1
  fi
}
export -f compile_one
export LLAMA_ROOT=$llama
fail=0
# The compiles start longest first, so that the last ones to finish are short (the link keeps the order of the sources): a
# unit's time from the last build in OUT (OUT/times, written as the units finish), else a guess from its name (the mmq
# instances and mmvq.cu take minutes, a plain .c file a second).
guess() {
  case $1 in
    */mmvq.cu) echo 600 ;;
    */mmq-instance-*) echo 400 ;;
    */fattn.cu|*/mmvf.cu|*/fattn-mma-f16-instance-*) echo 240 ;;
    */fattn-tile-instance-*) echo 150 ;;
    */mmf-instance-*) echo 50 ;;
    */fattn-vec-instance-*) echo 25 ;;
    *.cu) echo 10 ;;
    *) echo 1 ;;
  esac
}
touch "$out/times"
while IFS=$'\t' read -r f kind; do
  t=$(awk -F '\t' -v f="$f" '$2 == f { t = $1 } END { print t }' "$out/times")
  printf '%s\t%s\t%s\n' "${t:-$(guess "$f")}" "$f" "$kind"
done < "$out/sources" | sort -t $'\t' -k1,1nr -s | cut -f2- > "$out/schedule"
export times=$out/times
tr '\t' '\n' < "$out/schedule" | xargs -d '\n' -n 2 -P "${JOBS:-2}" bash -c 'compile_one "$0" "$1"' || fail=1
[ $fail = 0 ] || { echo "compile failures: see $out/obj/*.log"; exit 1; }

objs=(); while IFS=$'\t' read -r f _; do objs+=("$out/obj/$(echo "${f#"$llama"/}" | tr / _).o"); done < "$out/sources"
if "$root/nfcxx" "${objs[@]}" -L"$cuda/lib64" -lcuda -lcublas -lcudart -lm -lpthread -lstdc++ \
   -o "$out/test-backend-ops" > "$out/link.log" 2>&1; then
  echo "linked $out/test-backend-ops (${#objs[@]} objects)"
else
  echo "FAIL link: $(grep -m3 'undefined\|error' "$out/link.log" | cut -c1-200)"; exit 1
fi
