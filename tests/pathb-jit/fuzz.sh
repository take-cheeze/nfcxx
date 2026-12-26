#!/usr/bin/env bash
# Random C programs (tests/pathb-jit/fuzz.rb) in process: what each prints as it is, it also prints when its functions are compiled again and its
# frames leave their code in loops, with counts that run out at different places (docs/notes/pathb-jit.md, "Into the new code from a loop").
#   tests/pathb-jit/fuzz.sh [FROM TO]     the seeds (each its own program)
#   PATHB_JIT_ARCH: tests/pathb-jit/arch.sh
#   PATHB_JIT_KEEP  a directory for the files of what fails
set -uo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root" || exit 2
. tests/pathb-jit/arch.sh
out=${PATHB_JIT_KEEP:-$tmp}
one() {
  local k=$1 d=$out/fuzz$1 opt=-O2 how
  mkdir -p "$d"
  [ $((k % 2)) = 1 ] || opt=-O0
  ruby tests/pathb-jit/fuzz.rb "$k" > "$d/x.c"
  env ${jitenv[@]+"${jitenv[@]}"} NFCXX_PATH=b NFCXX_PATHB_IL=1 ./nfcxx -w $opt -c "$d/x.c" -o "$d/x.ssa" > "$d/err" 2>&1 || { echo "FAIL $k (nfcxx): $(head -1 "$d/err")"; return; }
  run() {
    # shellcheck disable=SC2086
    timeout 100 ${jitexec[@]+"${jitexec[@]}"} "$jit/pathb-jit" $libs "$@" "$d/x.ssa" 2> "$d/err"
    echo "status $?"
  }
  run > "$d/want"
  tail -1 "$d/want" | grep -q '^status 0$' || { echo "FAIL $k: $(tail -1 "$d/want") $(head -1 "$d/err")"; return; }
  for how in "--slots --profile 2 --tier 40 --osr 40" "--profile 7 --osr 0" "--auto --profile 3" "--auto-thread --profile 50" "--auto --profile 300"; do
    # shellcheck disable=SC2086
    run $how > "$d/got"
    cmp -s "$d/want" "$d/got" || { echo "FAIL $k ($how): $(tail -1 "$d/got") $(head -1 "$d/err")"; return; }
  done
  echo "ok $k"
  rm -r "$d"
}
export -f one
export out jit libs="${jitlib[*]-}" exec="${jitexec[*]-}" envs="${jitenv[*]-}"
seq "${1:-1}" "${2:-24}" |
  xargs -P "$(nproc)" -I{} bash -c 'read -r -a jitexec <<< "$exec"; read -r -a jitenv <<< "$envs"; one "$1"' _ {} > "$tmp/log"
grep '^FAIL' "$tmp/log"
echo "pathb-jit fuzz: $(grep -c '^ok ' "$tmp/log") passed, $(grep -c '^FAIL ' "$tmp/log") failed"
! grep -q '^FAIL ' "$tmp/log" && grep -q '^ok ' "$tmp/log"
