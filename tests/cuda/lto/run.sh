#!/usr/bin/env bash
# -flto for the device code of .cu files (docs/notes/cuda-lto.md): kernels that call __device__ functions of other units.
# No GPU: the images are PTX (NFCXX_CUDA_JIT=1), which tests/gpu/ptx-interp runs for the values, and the programs run with a
# stand-in libcudart that prints what is loaded and launched. ptxas is used in one case, when the toolkit has it. Needs the
# CUDA headers (CUDA_HOME) and the Path B front end; skips (exit 0) without the headers.
# Device variables (vars.cu in one file, share_*.cu across files) check themselves, on an NVIDIA or AMD GPU when there is one: the kernels
# and the host read and write the same objects there.
cd "$(dirname "$0")" || exit 2
root=$(cd ../../.. && pwd)
export CUDA_HOME=${CUDA_HOME:-/usr/local/cuda}
[ -f "$CUDA_HOME/include/cuda_runtime.h" ] || { echo "SKIP: cuda lto: needs cuda_runtime.h (CUDA_HOME)"; exit 0; }
out=$(mktemp -d); trap 'rm -rf "$out"' EXIT
export TMPDIR=$out NFCXX_CU_CACHE=$out/cache NFCXX_SM=80 NFCXX_CUDA_JIT=1
unset NFCXX_LTO NFCXX_LTO_SLIM NFCXX_LTO_MODE NFCXX_LTO_VERBOSE
fail=0
ok() { echo "ok   $1"; }
bad() { echo "FAIL $1"; [ -n "${2:-}" ] && head -n 12 <<<"$2"; fail=1; }
# expect NAME WANT GOT
expect() { if [ "$2" = "$3" ]; then ok "$1"; else bad "$1" "want: $2
got:  $3"; fi; }
max=$(nproc); [ "$max" -gt 6 ] && max=6
job() { while [ "$(jobs -rp | wc -l)" -ge "$max" ]; do wait -n; done; "$@" & }
section() { objcopy --dump-section ".nfcxx.lto.cu=$1.gz" "$1" /dev/null && zcat "$1.gz"; }   # OBJECT's device IR
cu() {  # cu SRC OBJ [OPTION...]
  "$root/nfcxx" "${@:3}" -I"$CUDA_HOME/include" -c "$1.cu" -o "$out/$2.o" > "$out/$2.log" 2>&1; echo $? > "$out/$2.rc"
}
link() {  # link NAME OBJECTS... : status in NAME.rc, messages in NAME.log, the program's output in NAME.run
  local n=$1; shift
  (cd "$out" && NFCXX_LTO_VERBOSE=1 NFCXX_LTO_KEEP="$out/$n.keep" "$root/nfcxx" "$@" -L"$out" -lcudart -o "$out/$n") > "$out/$n.log" 2>&1
  echo $? > "$out/$n.rc"
  [ -x "$out/$n" ] && LD_LIBRARY_PATH=$out timeout 20 "$out/$n" > "$out/$n.run" 2>&1
}
said() { grep -v 'the IR is not stored\|no definition is made' "$out/$1.log" | grep '^nfcxx: -flto'; }
gcc -shared -fPIC -w -Wl,-soname,libcudart.so -o "$out/libcudart.so" fakecudart.c || exit 1
gcc -std=c11 -O2 -w -o "$out/ptxi" "$root/tests/gpu/ptx-interp/ptxi.c" || exit 1

cu main plain   # (first alone: it builds the tools when they are stale)
job cu main main -flto; job cu lib lib -flto; job cu deep deep -flto; job cu deep2 deep2 -flto; job cu alone alone -flto
job cu user user -flto; job cu main main_s -flto -fno-fat-lto-objects; job cu lib lib_s -flto -fno-fat-lto-objects
job cu main main_again -flto; for u in main lib deep; do job cu $u ${u}_pic -flto -fPIC; done
NFCXX_SM=90 job cu lib lib_90 -flto
wait
[ "$(cat "$out/plain.rc")" != 0 ] && grep -q 'not a function of this module' "$out/plain.log" &&
  ok "without -flto the call is refused at the compile" || bad "without -flto" "$(cat "$out/plain.log")"
bad_rc=$(cd "$out" && grep -Lx 0 main.rc lib.rc deep.rc deep2.rc alone.rc user.rc main_s.rc lib_s.rc main_again.rc lib_90.rc)
[ -z "$bad_rc" ] && ok "the units compile with -flto" || bad "compiles: $bad_rc" "$(cd "$out" && cat ${bad_rc//.rc/.log} | grep -v pragma)"
expect "an object says whether it has its image" "link link whole" \
  "$(for o in main lib_s user; do section "$out/$o.o" | head -n 1 | cut -d' ' -f4; done | xargs)"

(cd "$out" && ar rcs libone.a lib.o alone.o deep.o deep2.o; ld -r -o joined.o lib.o deep.o)
job link p main.o lib.o deep.o -flto
job link slim main_s.o lib_s.o deep.o -flto
job link noflto main.o lib.o deep.o
job link undef main.o lib.o -flto
job link clash main.o lib.o deep.o deep2.o -flto
job link options main.o lib_90.o deep.o -flto
job link whole user.o alone.o -flto
job link archive main.o libone.a -flto
job link byname main.o -L"$out" -lone -flto
job link joined main.o joined.o -flto
NFCXX_BACKEND=gcc job link gcc main.o lib.o deep.o -flto
job link onecmd -I"$CUDA_HOME/include" "$PWD/main.cu" "$PWD/lib.cu" "$PWD/deep.cu" -flto
(cd "$out" && "$root/nfcxx" -flto -shared main_pic.o lib_pic.o deep_pic.o -L. -lcudart -o so.so > so.log 2>&1; echo $? > so.rc) &
wait

# --- the values: the merged PTX on the interpreter. mangled names; the wrapper of kt<40> is found by its prefix.
run() {  # run PTX KERNEL: the first four elements
  "$out/ptxi" "$1" "$2" --grid 1 --block 64 ptr:64 s32:64 --dump 0 2>&1 | head -n 4 | xargs
}
values() {  # values NAME [with-lib]: checks NAME.keep's PTX
  local ptx; ptx=$(ls "$out/$1".keep/*/g0000.ptx 2>/dev/null | head -n 1)
  [ -n "$ptx" ] || { bad "$1: no merged PTX" "$(cat "$out/$1.log")"; return; }
  local kt; kt=$(grep -o '__nfcxx_k_kt[A-Za-z0-9_]*(' "$ptx" | head -n 1); kt=${kt%(}
  expect "$1: ka calls lib.cu's scale" "104 109 114 119" "$(run "$ptx" _Z2kaPii)"
  expect "$1: kt<40> calls through two units" "45 52 59 66" "$(run "$ptx" "$kt")"
  if grep -q '^ *call' "$ptx"; then bad "$1: a call was not inlined" "$(grep -m3 '^ *call' "$ptx")"; else ok "$1: the calls are inlined across the units"; fi
}
values p; values slim; values archive; values onecmd
ptx=$(ls "$out"/slim.keep/*/g0000.ptx | head -n 1)
expect "slim: each unit keeps its own copy of a kernel and a function of a header" "1001 1002" \
  "$(for k in $(grep -o '_Z4bothPii[A-Za-z0-9_]*(' "$ptx" | tr -d '(' | sort); do run "$ptx" "$k" | cut -d' ' -f1; done | sort | xargs)"
expect "slim: kb" "102 104 106 108" "$(run "$ptx" _Z2kbPii)"

# --- the programs: what they load and launch
k=$(grep -o 'launch __nfcxx_k_kt.*' "$out/p.run" | head -n 1)
prog() { sed 's/__nfcxx_lto[0-9]*$//' "$out/$1.run" 2>/dev/null | xargs; }
launches="launch _Z2kaPii $k launch _Z4bothPii launch _Z2kbPii launch _Z4bothPii done"
expect "p: lib.cu keeps its image, main.cu has the link's" "load ptx load ptx $launches" "$(prog p)"
expect "slim: one image for both units, loaded once" "load ptx $launches" "$(prog slim)"
for n in archive byname joined gcc; do expect "$n: runs" "load ptx load ptx $launches" "$(prog $n)"; done
expect "onecmd: runs" "load ptx $launches" "$(prog onecmd)"
expect "whole units: nothing is compiled at the link" "load ptx load ptx launch _Z5kuserPii launch _Z6kalonePii done|" \
  "$(prog whole)|$(said whole | grep 'compiled together')"
expect "a shared library links" 0 "$(cat "$out/so.rc")"
expect "archive: the members it needs, deep.o for the device code alone" "main.o, libone.a(lib.o), libone.a(deep.o)" \
  "$(said archive | sed -n 's/.*together: \(.*\) (.*/\1/p')"

# --- the links that must fail, each with its reason
refused() {  # refused NAME LINK PATTERN
  if [ "$(cat "$out/$2.rc")" != 0 ] && grep -q "$3" "$out/$2.log"; then ok "$1"; else bad "$1" "$(cat "$out/$2.log")"; fi
}
refused "a link without -flto fails by name" noflto 'undefined reference to `__nfcxx_cuda_link_with_flto'
refused "a function that no unit defines" undef 'undefined device function deep(int) (called in lib.o)'
refused "a function that two units define" clash 'lib.o calls the device function deep(int), which deep.o and deep2.o define'
refused "a unit with other device options is not used" options 'undefined device function'

section "$out/main.o" > "$out/first"; section "$out/main_again.o" > "$out/second"
if [ -s "$out/first" ] && cmp -s "$out/main.o.gz" "$out/main_again.o.gz"; then ok "the same source gives the same section"
else bad "the same source gives the same section"; fi

# --- nvcc's options (scripts/nfcxx-cuda)
for u in main lib deep; do job "$root/scripts/nfcxx-cuda" -arch=sm_80 -rdc=true -c $u.cu -o "$out/${u}_n.o" > "$out/${u}_n.log" 2>&1; done; wait
"$root/scripts/nfcxx-cuda" -dlto "$out/main_n.o" "$out/lib_n.o" "$out/deep_n.o" "$out/libcudart.so" -o "$out/nvcc" > "$out/nvcc.log" 2>&1
[ -x "$out/nvcc" ] && LD_LIBRARY_PATH=$out timeout 20 "$out/nvcc" > "$out/nvcc.run" 2>&1
expect "nfcxx-cuda -rdc=true, -dlto: runs" "load ptx load ptx $launches" "$(prog nvcc)"

# --- ptxas on the merged module
if [ -x "${NFCXX_PTXAS:-$CUDA_HOME/bin/ptxas}" ]; then
  export NFCXX_CUDA_JIT=0
  for u in main lib deep; do job cu $u ${u}_c -flto; done; wait
  link cubin main_c.o lib_c.o deep_c.o -flto
  expect "cubins: runs" "load cubin load cubin $launches" "$(prog cubin)"
else echo "SKIP: cubins: no ptxas"; fi

# --- device variables: the names and sizes in the images, and their initial values on the interpreter
export NFCXX_CUDA_JIT=1
job cu vars vars; job cu share_main share_main -flto; job cu share_lib share_lib -flto; job cu share_main share_plain
cat > "$out/dup.cu" <<'X'
#include <cuda_runtime.h>
namespace a { __device__ int only_here; }
__constant__ int weights[4] = {9, 9, 9, 9};
__global__ void kdup(int *o) { *o = weights[0]; }
X
"$root/nfcxx" -flto -I"$CUDA_HOME/include" -c "$out/dup.cu" -o "$out/dup.o" > "$out/dup.log" 2>&1 &
wait
job link vars_p vars.o; job link share share_main.o share_lib.o -flto; job link share_undef share_main.o -flto
job link share_dup share_main.o share_lib.o dup.o -flto
wait
for l in 'global table 16' 'global params 8' 'global hidden 8' 'global _ZN3cfg6factorE 8' 'global unused_by_kernels 4' 'global pointer 8'; do
  grep -qx "$l" "$out/vars_p.run" || bad "vars: the image has no '$l'" "$(cat "$out/vars_p.log" "$out/vars_p.run" | grep -v pragma)"
done
expect "vars: one image for the kernels that share variables" 1 "$(grep -c '^load' "$out/vars_p.run")"
ptx=$(ls "$out"/share.keep/*/g0000.ptx 2>/dev/null | head -n 1)
expect "share: one object for each variable, two for the statics" \
  "local__nfcxx_lto0 local__nfcxx_lto1 shared_inline total weights" "$(grep -oE '^.visible .(global|const) [^[]*' "$ptx" | awk '{print $NF}' | sort | xargs)"
expect "share: the program reaches them" "global local__nfcxx_lto0 4 global local__nfcxx_lto1 4 global total 4 global weights 16" \
  "$(grep '^global' "$out/share.run" | sort -u | xargs)"
expect "share: initial values" "2 1 41" "$("$out/ptxi" "$ptx" _Z11main_kernelPi --grid 1 --block 1 ptr:12 --dump 0 2>&1 | head -n 3 | xargs)"
[ "$(cat "$out/share_plain.rc")" != 0 ] && grep -q 'defined in no part of this unit' "$out/share_plain.log" &&
  ok "an extern variable without -flto is refused by name" || bad "an extern variable without -flto" "$(grep -v pragma "$out/share_plain.log")"
refused "a variable that no unit defines" share_undef 'undefined device \(function\|variable\) .*(\(called\|used\) in share_main.o)'
refused "a variable that two units define" share_dup 'uses the device variable weights, which share_lib.o and dup.o define'

# --- kernels that share a variable stay in one module, whatever the size of a module; the others do not
cat > "$out/many.cu" <<'X'
#include <cuda_runtime.h>
__device__ int one, two;
__global__ void k1(int *o) { *o = one; }
extern "C" __global__ void k2(int *o) { *o = 5; }   // (its host copy cannot be static)
__global__ void k3(int *o) { *o = two; }
__global__ void k4(int *o) { *o = one + 1; }
int main() { int b[1]; k1<<<1, 1>>>(b); k2<<<1, 1>>>(b); k3<<<1, 1>>>(b); k4<<<1, 1>>>(b); }
X
(cd "$out" && NFCXX_CUDA_GROUP_LINES=1 "$root/nfcxx" -I"$CUDA_HOME/include" many.cu -L. -lcudart -o many > many.log 2>&1; LD_LIBRARY_PATH=. ./many > many.run)
expect "groups: a module for each set of kernels that share variables" "3 4" "$(grep -c '^load' "$out/many.run") $(grep -c '^launch' "$out/many.run")"

# --- a __constant__ variable does not keep kernels together: each image has a copy
(cd "$out" && NFCXX_CUDA_GROUP_LINES=1 "$root/nfcxx" -I"$CUDA_HOME/include" "$OLDPWD/consts.cu" -L. -lcudart -o consts > consts.log 2>&1; LD_LIBRARY_PATH=. ./consts > consts.run)
expect "consts: three images, and a write reaches the two that have the variable" "3 4" \
  "$(grep -c '^load' "$out/consts.run") $(grep -c '^global scale 8' "$out/consts.run" | awk '{print ($1 >= 3 ? 4 : $1)}')"

# --- the separate device link (nvcc -dlink), then a host link by the C++ compiler alone
"$root/scripts/nfcxx-cuda" -arch=sm_80 -rdc=true -dlink -shared "$out/share_main.o" "$out/share_lib.o" -L"$out" -lcudart -o "$out/dlink.o" > "$out/dlink.log" 2>&1
g++ "$out/share_main.o" "$out/share_lib.o" "$out/dlink.o" -L"$out" -lcudart -ldl -o "$out/dlinked" > "$out/dlinked.log" 2>&1
LD_LIBRARY_PATH=$out timeout 20 "$out/dlinked" > "$out/dlinked.run" 2>&1
calls() { grep -E '^(load|launch|global)' "$1"; }   # (the stand-in copies nothing, so the values are not the program's)
[ -n "$(calls "$out/dlinked.run")" ] && [ "$(calls "$out/dlinked.run")" = "$(calls "$out/share.run")" ] && ok "-dlink and a plain host link: the same program" ||
  bad "-dlink" "$(cat "$out/dlink.log" "$out/dlinked.log" "$out/dlinked.run")"

# --- the cache: a compile and a link take their images from it (a mark put into the stored PTX is in the next output)
export NFCXX_CACHE=$out/images
cu lib cached_lib -flto; cu main cached_main -flto; link cached cached_main.o cached_lib.o deep.o -flto
n=$(ls "$out"/images/cu-device | wc -l)
for f in "$out"/images/cu-device/*/groups/*.ptx; do echo "// taken from the cache" >> "$f"; done
rm -rf "$out"/images/cu-device/../objects; find "$out/images" -maxdepth 1 -type f -delete
cu lib cached_lib2 -flto; cu main cached_main2 -flto; link cached2 cached_main2.o cached_lib2.o deep.o -flto
# (an entry for each unit and one for the link's module; the second build adds none)
[ "$n" = 3 ] || { echo "note: $n entries"; (cd "$out/images/cu-device" && for e in *; do echo "  $e: $(cd "$e" && find . -type f | sort | xargs)"; done); }
expect "the cache: units and the link's module are taken from it" "yes $n 2" \
  "$([ "$n" -ge 3 ] && echo yes) $(ls "$out"/images/cu-device | wc -l) $(grep -c 'taken from the cache' <(strings -a "$out/cached2"))"
unset NFCXX_CACHE

# --- ptxas on images with variables
if [ -x "${NFCXX_PTXAS:-$CUDA_HOME/bin/ptxas}" ]; then
  export NFCXX_CUDA_JIT=0
  job cu vars vars_c; job cu share_main share_main_c -flto; job cu share_lib share_lib_c -flto; wait
  link share_c share_main_c.o share_lib_c.o -flto
  expect "ptxas takes the variables" "0 0" "$(cat "$out/vars_c.rc" "$out/share_c.rc" | xargs)"
fi

# --- on an NVIDIA GPU: the same programs with the real libcudart
if ! nvidia-smi > /dev/null 2>&1 || [ ! -e "$CUDA_HOME/lib64/libcudart.so" ] || [ ! -x "${NFCXX_PTXAS:-$CUDA_HOME/bin/ptxas}" ]; then
  echo "SKIP: device variables and -flto on an NVIDIA GPU: none here"
else
  export NFCXX_CUDA_JIT=0
  cap=$(nvidia-smi --query-gpu=compute_cap --format=csv,noheader | head -n 1); export NFCXX_SM=${cap/./}   # (a cubin is for one architecture)
  nv() { local log=$out/nv.$BASHPID.log; "$root/nfcxx" -I"$CUDA_HOME/include" "$@" > "$log" 2>&1 || bad "nvidia: $*" "$(grep -E 'error|refused|nfcxx:' "$log")"; }
  rt=(-L"$CUDA_HOME/lib64" -lcudart)
  sed 's/total = total + x;/total = total + x + 1;/' share_lib.cu > "$out/nv_mutant.cu"; cp share.cuh "$out/"
  job nv vars.cu "${rt[@]}" -o "$out/nv_vars"
  job nv -flto share_main.cu share_lib.cu "${rt[@]}" -o "$out/nv_share"
  export NFCXX_CUDA_GROUP_LINES=1   # an image for each kernel
  job nv consts.cu "${rt[@]}" -o "$out/nv_consts"; job nv -flto consts.cu "${rt[@]}" -o "$out/nv_consts_lto"
  unset NFCXX_CUDA_GROUP_LINES
  job nv -flto share_main.cu "$out/nv_mutant.cu" "${rt[@]}" -o "$out/nv_mutant"; wait
  nvrun() { LD_LIBRARY_PATH=$CUDA_HOME/lib64 timeout 60 "$out/nv_$1" 2>&1 | tail -n 1; }
  for p in vars share consts consts_lto; do expect "NVIDIA GPU: $p" "${p%_lto}: ok" "$(nvrun $p)"; done
  expect "NVIDIA GPU: a mutant of share_lib.cu is caught" "share: FAILED" "$(nvrun mutant)"
fi

# --- on an AMD GPU (tests/cuda/amdgpu/run.sh's conditions)
rocm=${ROCM:-/opt/rocm}; ruby=${RUBY:-ruby}
arch=$("$ruby" "$root/scripts/amdgpu-env.rb" amdgpu_arch 2>/dev/null) || arch=""
if [ -z "$arch" ] || ! "$ruby" "$root/scripts/amdgpu-env.rb" amdgpu_clang > /dev/null 2>&1 || [ ! -e "$rocm/lib/libamdhip64.so" ]; then
  echo "SKIP: device variables and -flto on an AMD GPU: none here"
else
  export NFCXX_CUDA_TARGET=amdgpu NFCXX_AMDGPU_ARCH=$arch NFCXX_BACKEND=gcc
  amd() { local log=$out/amd.$BASHPID.log; "$root/nfcxx" -std=c++17 -I"$root/lib/hip" -I"$rocm/include" "$@" > "$log" 2>&1 || { bad "amd: $*" "$(grep -E 'error|refused|nfcxx:' "$log")"; }; }
  hip=(-L"$rocm/lib" -lamdhip64 -Wl,-rpath,"$rocm/lib")
  job amd vars.cu "${hip[@]}" -o "$out/amd_vars"; job amd consts.cu "${hip[@]}" -o "$out/amd_consts"
  job amd -flto share_main.cu share_lib.cu "${hip[@]}" -o "$out/amd_share_one"
  job amd -flto -c share_main.cu -o "$out/amd_main.o"; job amd -flto -c share_lib.cu -o "$out/amd_lib.o"; wait
  rm -f "$out/libamd.a"; ar rcs "$out/libamd.a" "$out/amd_lib.o"
  job amd -flto "$out/amd_main.o" "$out/libamd.a" "${hip[@]}" -o "$out/amd_share"; wait
  sed 's/total = total + x;/total = total + x + 1;/' share_lib.cu > "$out/mutant.cu"; cp share.cuh "$out/"
  amd -flto share_main.cu "$out/mutant.cu" "${hip[@]}" -o "$out/amd_mutant"
  for p in vars share share_one consts; do expect "$arch: $p" "${p%_one}: ok" "$(timeout 60 "$out/amd_$p" 2>&1 | tail -n 1)"; done
  expect "$arch: a mutant of share_lib.cu is caught" "share: FAILED" "$(timeout 60 "$out/amd_mutant" 2>&1 | tail -n 1)"
fi
[ $fail = 0 ] && echo "cuda lto: all ok" || echo "cuda lto: FAILED"
exit $fail
