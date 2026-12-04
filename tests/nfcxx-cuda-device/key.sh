#!/usr/bin/env bash
# The device image cache key of scripts/nfcxx-cuda-device.rb (--key, the port of cu_device_key). Each case is a tree (the
# device unit, the emitter's sources, a ptxas stub, the toolkit's absence), the environment, the flags and the -D/-U words.
# Environment words are NAME=VALUE, with @W@ for the case's tree.
#
# The expected keys are pinned: they were the keys the bash cu_device_key of the frozen driver (tests/nfcxx-cuda-device/
# nfcxx-bash, origin/main c06e138fb) printed for each case, so the port is no longer checked against a copy of the bash
# function. They were pinned again when the key text gained the line of the float and check options (fmad, fast-math,
# checks), which change the device code. The keys hash file contents and the flags only, so they do not change from one
# run to the next.
#
# cpfe-missing is not pinned. Its key hashes a "missing <path>" line for the absent PATHB_CPFE, and that path is inside
# this run's temporary tree, so the value differs on every run. The case checks its structure instead: the port exits 0,
# prints a 40-digit hex key, prints the same key on a second run of the same tree, and that key is not the default key (the
# missing file changes the key).
#   tests/nfcxx-cuda-device/key.sh     exit 1 on a mismatch
cd "$(dirname "$0")/../.." || exit 2
work=$(mktemp -d) || exit 2
trap 'rm -rf "$work"' EXIT
pass=0; fail=0

# pinned NAME: the key the frozen driver's cu_device_key prints for the case NAME
pinned() {
  case $1 in
    default) echo 72be6344e3932881557df858648e6d77e0a4190e ;;
    defines) echo 941c9377712b0904f5bf4a9c1f2f252c38ced738 ;;
    quoted-defines) echo 9f9051590e43c68c8204033381e127b616911a23 ;;
    non-ascii-define) echo a263692c2bee3b8321685c2a7a3019ba0d608a6f ;;
    empty-define) echo fdad7cbef932197d66b217f0334ad0411994317a ;;
    ir-opt-off) echo 183c00f47580a32c14e520cc4f8d65bb1371caeb ;;
    ir-opt-inline) echo 390b1732becc40574a3bc56dc6fe3314b072a58e ;;
    ir-opt-empty) echo 9b03f7933059f8a68958f32c7d6c939e8f7b2778 ;;
    promote-unroll-struct-0) echo 7f61532b9886392df6de8ebf55d2bd5b6df3ff0d ;;
    sm-80-budgets) echo e471f7e92ecacf9d3a7b49a31910e459203f7566 ;;
    inline-device-0) echo 980ae7ff193d61f678dfc1f2efa70103091c172d ;;
    jit-ptx) echo 23f7e6194f754aecacc878fb0294ae72d9fcfe95 ;;
    pathb-base-missing) echo 260dd64110fe7163cb4f75b908ecb4d0e6f760a3 ;;
    jit-no-ptxas-path) echo 19096f36c5043072e898136518044dc894a61a88 ;;
    *) return 1 ;;  # cpfe-missing: structural check, see above
  esac
}

mk_tree() {  # mk_tree W: the case's tree (the tools' stand-ins are text; the ptxas stub prints a version with two lines)
  local w=$1
  rm -rf "$w"
  mkdir -p "$w/root/scripts" "$w/root/build/pathb/edg-base" "$w/root/build/pathb/cmake/bin" "$w/tmp" "$w/bin" || exit 2
  echo "ir passes" > "$w/root/scripts/pathb-ir-opt.rb"
  echo "pathb dump" > "$w/root/scripts/pathb-dump.rb"
  echo "host sys" > "$w/root/scripts/host-sys.rb"
  echo "ptx emit" > "$w/root/build/pathb-ptx-emit"
  echo "cpfe" > "$w/root/build/pathb/cmake/bin/cpfe"
  printf 'one\n' > "$w/root/build/pathb/edg-base/one.h"
  printf 'two two' > "$w/root/build/pathb/edg-base/two.h"
  printf '__global__ void k(){}\n' > "$w/tmp/x.dev.cpp"
  printf 'k\n' > "$w/tmp/x.dev.kernels"
  printf '#!/bin/sh\necho "ptxas: NVIDIA (stub)"\necho "Cuda compilation tools, release 13.5, V13.5.1"\n' > "$w/bin/ptxas"
  chmod +x "$w/bin/ptxas"
  : > "$w/x.cu"
}

check() {  # check NAME "ENV..." "DEF|DEF..." "FLAG..."  (DEFs are separated by |, so a -D word may hold a space; FLAG: --ir-opt=V, ...)
  local name=$1 envs=$2 defs=$3 flags=$4 w=$work/case e d
  mk_tree "$w"
  envs=${envs//@W@/$w}
  local -a envw defw flagw
  read -r -a envw <<< "$envs"; IFS='|' read -r -a defw <<< "$defs"; read -r -a flagw <<< "$flags"
  local nenv=() ndef=()
  for e in ${envw[@]+"${envw[@]}"}; do nenv+=("--nfcxx-env=$e"); done
  for d in ${defw[@]+"${defw[@]}"}; do ndef+=("--cflag=$d"); done
  # the port's key for this case's tree
  port_key() {
    env -i PATH="$PATH" ruby scripts/nfcxx-cuda-device.rb --key --root="$w/root" --tmp="$w/tmp" \
      "--nfcxx-env=CUDA_HOME=$w/no-toolkit" ${nenv[@]+"${nenv[@]}"} ${ndef[@]+"${ndef[@]}"} ${flagw[@]+"${flagw[@]}"} \
      "$w/x.cu" 2>&1
  }
  local ro rs ro2 rs2 want
  ro=$(port_key); rs=$?
  if want=$(pinned "$name"); then
    if [ "$rs" = 0 ] && [ "$ro" = "$want" ]; then
      pass=$((pass + 1)); echo "ok   $name ($ro)"
    else
      fail=$((fail + 1)); echo "FAIL $name: pinned [$want], port [$ro] status $rs"
    fi
  else
    # structural check for a key that varies per run (see the header)
    ro2=$(port_key); rs2=$?
    if [ "$rs" = 0 ] && [ "$rs2" = 0 ] && [ "$ro" = "$ro2" ] && [[ $ro =~ ^[0-9a-f]{40}$ ]] && [ "$ro" != "$(pinned default)" ]; then
      pass=$((pass + 1)); echo "ok   $name (structure: 40 hex, stable within a run, not the default key)"
    else
      fail=$((fail + 1)); echo "FAIL $name: port [$ro] status $rs, second run [$ro2] status $rs2"
    fi
  fi
}

check default "NFCXX_PTXAS=@W@/bin/ptxas" "" ""
check defines "NFCXX_PTXAS=@W@/bin/ptxas" "-DA=1|-DNAME=a b|-U_X" ""
check quoted-defines "NFCXX_PTXAS=@W@/bin/ptxas" '-DQ="x"|-DD=$v|-DHASH=#x|-DTILDE=~x|-DBR={a}|-DBS=a\b|-DT=a	tab' ""
check non-ascii-define "NFCXX_PTXAS=@W@/bin/ptxas" "-DNAME=é" ""
check empty-define "NFCXX_PTXAS=@W@/bin/ptxas" "-DE=" ""
check ir-opt-off "NFCXX_PTXAS=@W@/bin/ptxas" "" "--ir-opt=off"
check ir-opt-inline "NFCXX_PTXAS=@W@/bin/ptxas" "" "--ir-opt=inline"
check ir-opt-empty "NFCXX_PTXAS=@W@/bin/ptxas" "" "--ir-opt="
check promote-unroll-struct-0 "NFCXX_PTXAS=@W@/bin/ptxas" "" "--promote-slots=0 --unroll=0 --struct-slots=0"
check sm-80-budgets "NFCXX_PTXAS=@W@/bin/ptxas NFCXX_SM=80 NFCXX_CUDA_MAX_CONST_BYTES=32768 NFCXX_CUDA_MAX_PTX_LINES=500" "" ""
check inline-device-0 "NFCXX_PTXAS=@W@/bin/ptxas NFCXX_INLINE_DEVICE=0" "" ""
check jit-ptx "NFCXX_PTXAS=@W@/bin/ptxas NFCXX_CUDA_JIT=1" "-DA=2" ""
check pathb-base-missing "NFCXX_PTXAS=@W@/bin/ptxas PATHB_BASE=@W@/no-such-dir" "" ""
check cpfe-missing "NFCXX_PTXAS=@W@/bin/ptxas PATHB_CPFE=@W@/no-such-cpfe" "" ""
check jit-no-ptxas-path "NFCXX_CUDA_JIT=1 PATHB_BASE=@W@/root/build/pathb/edg-base" "" ""

# bash_quote (printf %q, the key's opts): every printable ASCII byte, alone and in the positions where the quoting differs
# (after a letter, after = and :, at the start), and the empty word. The port's quoting must print what bash prints.
quoting() {
  local -a words=()
  local i w p
  for p in '%s' 'a%s' 'a=%s' 'a:%s' '%sb'; do
    for ((i = 32; i < 127; i++)); do
      printf -v w "$p" "$(printf "\\$(printf '%03o' "$i")")"
      words+=("$w")
    done
  done
  words+=("")
  local bo ro
  bo=$(for w in "${words[@]}"; do printf ' %q\n' "$w"; done)
  ro=$(ruby -e 'require "./scripts/nfcxx-cuda-device"; ARGV.each { |w| puts(" " + bash_quote(w)) }' -- "${words[@]}")
  if [ "$bo" = "$ro" ]; then pass=$((pass + 1)); echo "ok   bash_quote (${#words[@]} words)"
  else fail=$((fail + 1)); echo "FAIL bash_quote differs from printf %q"; diff <(printf '%s\n' "$bo") <(printf '%s\n' "$ro") | head -6; fi
}
quoting

echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
