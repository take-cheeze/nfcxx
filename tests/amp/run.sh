#!/usr/bin/env bash
# C++ AMP tests (lib/amp/include/amp.h, docs/notes/amp.md). Each program prints "NAME ok". restrict(...) is checked by
# nfcxx only: the restrict test and the rejected programs need it.
#   host path    scripts/sycl-build.rb --amp --cpu with g++, and with nfcxx when it is built.
#   Vulkan path  --backend=vulkan with nfcxx (lavapipe will do). Skips when nfcxx, spirv-val, the loader or a device is
#                missing.
set -uo pipefail
cd "$(dirname "$0")"
root=$(cd ../.. && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
fail=0
tests=(saxpy views array_atomics tiles textures refs math sampler host_api mipmaps math2 accuracy device_mem)
nfcxx_tests=(restrict members property)
have_nfcxx=0
[ -x "$root/build/edg/bin/eccp" ] && have_nfcxx=1

# run LABEL NAME BUILD-ARGS...
run() {
  local label=$1 t=$2; shift 2
  local bin="$out/$label.$t"
  if ! "$root/scripts/sycl-build.rb" --amp "$@" "$t.cpp" -o "$bin" > "$bin.log" 2>&1; then
    echo "$label $t: FAIL (build)"; grep -v prelinker "$bin.log" | head -5; return 1
  fi
  "$bin" > "$bin.out" 2> "$bin.err"; local rc=$?
  if [ $rc = 70 ] && grep -q "Vulkan runtime" "$bin.err"; then echo "SKIP: $label: no usable Vulkan device"; return 70; fi
  if [ $rc = 0 ] && [ "$(tail -1 "$bin.out")" = "$t ok" ]; then
    echo "$label $t: ok"
  else
    echo "$label $t: FAIL (exit $rc)"; cat "$bin.err" "$bin.out" | tail -5; return 1
  fi
}

# Each check runs in the background with its report in a file of its own; "report" prints them in the order started. A
# check fails by exiting non-zero.
jobs_max=$(nproc 2>/dev/null || echo 4)
n=0
pids=()
spawn() {
  while [ "$(jobs -rp | wc -l)" -ge "$jobs_max" ]; do wait -n || true; done
  n=$((n + 1))
  "$@" > "$out/report.$n" 2>&1 &
  pids[n]=$!
}
report() {
  local i
  for i in $(seq 1 $n); do
    wait "${pids[i]}" || [ $? = 70 ] || fail=1
    cat "$out/report.$i"
  done
  n=0
  pids=()
}

for t in "${tests[@]}"; do
  spawn run "host-g++  " "$t" --cpu --cxx=g++ -DAMP_CPU
  [ $have_nfcxx = 1 ] && spawn run "host-nfcxx" "$t" --cpu --cxx="$root/nfcxx" -DAMP_CPU
done

# refused NAME MESSAGE SOURCE: the program must not build, and the compiler must say MESSAGE
refused() {
  printf '#include <amp.h>\nusing namespace concurrency;\n%s\n' "$3" > "$out/$1.cpp"
  if "$root/scripts/sycl-build.rb" --amp --cpu --cxx="$root/nfcxx" "$out/$1.cpp" -o "$out/$1.bin" > "$out/$1.log" 2>&1; then
    echo "refused    $1: FAIL (it built)"; return 1
  elif grep -q "$2" "$out/$1.log"; then
    echo "refused    $1: ok"
  else
    echo "refused    $1: FAIL (another error)"; grep -v prelinker "$out/$1.log" | head -5; return 1
  fi
}

# refused_lines NAME: NAME.cpp must not build, with the error that each "// ERR: text" line names on that line, and no
# error elsewhere. One compile checks them all.
refused_lines() {
  local t=$1 log="$out/$1.log" bad=0 n text
  if "$root/scripts/sycl-build.rb" --amp --cpu --cxx="$root/nfcxx" "$t.cpp" -o "$out/$t.bin" > "$log" 2>&1; then
    echo "refused    $t: FAIL (it built)"; return 1
  fi
  while IFS=: read -r n text; do
    text=${text##*// ERR: }
    grep -F "$t.cpp\", line $n: error" "$log" | grep -qF -- "$text" || { echo "refused    $t: no \"$text\" on line $n"; bad=1; }
  done < <(grep -n '// ERR: ' "$t.cpp")
  for n in $(grep -o "$t.cpp\", line [0-9]*: error" "$log" | sed 's/.*line \([0-9]*\).*/\1/' | sort -un); do
    sed -n "${n}p" "$t.cpp" | grep -q '// ERR: ' || { echo "refused    $t: unexpected error on line $n"; grep -A3 -F "line $n: error" "$log" | head -4; bad=1; }
  done
  if [ $bad = 0 ]; then echo "refused    $t: ok ($(grep -c '// ERR: ' "$t.cpp") lines)"; else return 1; fi
}

if [ $have_nfcxx = 1 ]; then
  for t in "${nfcxx_tests[@]}"; do
    spawn run "host-nfcxx" "$t" --cpu --cxx="$root/nfcxx" -DAMP_CPU
  done
  spawn refused_lines restrict_body
  spawn refused_lines restrict_more
  spawn refused kernel_calls_cpu "cannot be called" 'void c() {} int main() { extent<1> e(1); parallel_for_each(e, [](index<1>) restrict(amp) { c(); }); }'
  spawn refused cpu_calls_amp "cannot be called" 'void a() restrict(amp) {} int main() { a(); }'
  spawn refused overlap "nothing in common" 'void v() restrict(amp) {} void v() restrict(cpu, amp) {} int main() {}'
fi

if [ $have_nfcxx = 1 ] && command -v spirv-val >/dev/null && ldconfig -p 2>/dev/null | grep libvulkan >/dev/null; then
  for t in "${tests[@]}" "${nfcxx_tests[@]}"; do
    spawn run "vulkan    " "$t" --backend=vulkan --cxx="$root/nfcxx"
  done
else
  echo "SKIP: vulkan: needs nfcxx, spirv-val and the Vulkan loader"
fi
report
exit $fail
