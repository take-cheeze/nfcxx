#!/usr/bin/env bash
# The check of scripts/nfcxx-cuda-device.rb against nfcxx's CUDA device build. For each case of
# tests/nfcxx-cuda-device/cases.txt, the case's tree is made (stub tools, a toolkit, a -I directory, a cache entry), the port
# prints the commands for it, and oracle.sh prints the commands nfcxx's build runs on the same tree and environment (recorded in
# golden/NAME.txt). The two must print the same lines in the same order, with the same status. A case the port refuses as
# "unported" (exit 3) is counted, not compared; every case needs its golden, unported or not.
#   tests/nfcxx-cuda-device/run.sh     runs every case; exit 1 on a mismatch
cd "$(dirname "$0")/../.." || exit 2
here=tests/nfcxx-cuda-device
src=$PWD/$here/fixtures/mul2.cu
work=$(mktemp -d) || exit 2
trap 'rm -rf "$work"' EXIT
pass=0; fail=0; skipped=0; ncases=0
# the per-user cache's directory is a hash of the object's absolute path, which is in a temporary directory here
cu_key='s#/cu/[0-9a-f]\{16\}\([/ ]\|$\)#/cu/KEY\1#g'

trim() { local s=$1; s=${s#"${s%%[![:space:]]*}"}; printf '%s' "${s%"${s##*[![:space:]]}"}"; }

setup() {  # setup W HAVE: the case's tree: nfcxx's root (W/root) with stub tools, the toolkit (W/cuda, W/nocuda), a -I directory (W/inc)
  local w=$1 have=$2 h
  rm -rf "$w"
  mkdir -p "$w/root/build" "$w/root/scripts" "$w/root/bin" "$w/tmp" "$w/home" "$w/cuda/include" "$w/cuda/bin" \
           "$w/nocuda/bin" "$w/inc" "$w/cache" || exit 2
  cp "$here"/fixtures/cuda/include/* "$w/cuda/include/" || exit 2
  cp "$here"/fixtures/inc/* "$w/inc/" || exit 2
  cp scripts/amdgpu-env.rb "$w/root/scripts/" || exit 2
  cp "$here/tool-stub" "$w/root/build/cuda-rewrite" || exit 2
  cp "$here/tool-stub" "$w/root/scripts/pathb-dump.rb" || exit 2
  cp "$here/tool-stub" "$w/root/bin/clang" || exit 2
  cp "$here/tool-stub" "$w/cuda/bin/ptxas" || exit 2
  cp "$here/tool-stub" "$w/cuda/bin/ptxas-alt" || exit 2
  cp "$here/tool-stub" "$w/nocuda/bin/ptxas" || exit 2
  for h in $have; do
    case $h in
      ptx-emit) cp "$here/tool-stub" "$w/root/build/pathb-ptx-emit" ;;
      amd-emit) cp "$here/tool-stub" "$w/root/build/pathb-amdgpu-emit" ;;
      cache-hit) mkdir -p "$w/cache/cu-device/abc123/groups" && : > "$w/cache/cu-device/abc123/ir" ;;
      *) echo "run.sh: unknown tree entry $h" >&2; exit 2 ;;
    esac
  done
}

while IFS= read -r line; do
  case $line in ''|'#'*) continue ;; esac
  ncases=$((ncases + 1))
  IFS='|' read -r name envs have kernels groups args <<< "$line"
  name=$(trim "$name"); envs=$(trim "$envs"); have=$(trim "$have")
  kernels=$(trim "$kernels"); groups=$(trim "$groups"); args=$(trim "$args")
  for v in envs have kernels groups args; do [ "${!v}" = - ] && printf -v "$v" '%s' ''; done
  if [ ! -r "$here/golden/$name.txt" ]; then
    fail=$((fail + 1)); echo "FAIL $name (no golden)"; continue
  fi
  w=$work/case
  envs=${envs//@W@/$w}; args=${args//@W@/$w}
  kernels=${kernels//,/ }; groups=${groups//,/ }
  read -r -a envw <<< "$envs"
  read -r -a argw <<< "$args"
  allenv=(HOME="$w/home" CUDA_HOME="$w/cuda" NFCXX_NPROC=4 "${envw[@]}")   # NFCXX_NPROC: the goldens' 4 jobs
  nenv=(); for e in "${allenv[@]}"; do nenv+=("--nfcxx-env=$e"); done
  kargs=(); for k in $kernels; do kargs+=("--kernel=$k"); done
  gargs=(); for g in $groups; do gargs+=("--group=$g"); done

  # the port, on the tree as it is before any tool runs
  setup "$w" "$have"
  mapfile -t facts < <({ find "$w" -type f -printf '--nfcxx-file=%p\n'; find "$w" -type d -printf '--nfcxx-dir=%p\n'; })
  pout=$(ruby scripts/nfcxx-cuda-device.rb --root="$w/root" --tmp="$w/tmp" "${nenv[@]}" "${facts[@]}" \
           "${kargs[@]}" "${gargs[@]}" "${argw[@]}" "$src" 2>&1); pst=$?
  if [ "$pst" = 3 ]; then
    skipped=$((skipped + 1)); echo "skip $name (${pout#unported: })"; continue
  fi

  # the recorded build (golden/NAME.txt, normalized when it was recorded)
  oout=$(bash "$here/oracle.sh" "$name"); ost=$?

  # the prefixes (OUT, APP, ENV1) are the redirections and environment of the next command: the oracle's stubs do not see them
  # the work tree, the checkout and the PID of a cache store's temporary directory are normalized as the goldens are
  pout=$(printf '%s\n' "$pout" | grep -v '^\(OUT\|APP\|ENV1\) ')
  pnorm=$(printf '%s\n' "$pout" | sed -e "s#$work#@WORK@#g" -e "s#$PWD#@REPO@#g" -e 's/\.tmp\.[0-9][0-9]*/.tmp.PID/g' -e "$cu_key")
  onorm=$(printf '%s\n' "$oout" | sed -e "$cu_key")
  if [ "$pst" = "$ost" ] && [ "$pnorm" = "$onorm" ]; then
    pass=$((pass + 1))
  else
    fail=$((fail + 1)); echo "FAIL $name (port status $pst, golden status $ost)"
    diff <(printf '%s\n' "$pnorm") <(printf '%s\n' "$onorm") | head -12 | sed 's/^/  /'
  fi
done < "$here/cases.txt"
# no golden without a case
ngold=$(ls "$here/golden" | wc -l)
[ "$ngold" = "$ncases" ] || { fail=$((fail + 1)); echo "FAIL goldens: $ngold golden files for $ncases cases"; }
# the phases: the prep, emit and finish plans together are the all-phase plan (the composition plans them one at a time, with the
# facts each stage made). The mul2 case with its group, and the cubin ptxas lines.
phase_fail=0
setup "$work/phase" "ptx-emit"
pargs=(--root="$work/phase/root" --tmp="$work/phase/tmp" "--nfcxx-env=CUDA_HOME=$work/phase/cuda" "--nfcxx-env=HOME=$work/phase/home"
       --kernel=mul2 --group=g0000.ptx)
mapfile -t facts < <({ find "$work/phase" -type f -printf '--nfcxx-file=%p\n'; find "$work/phase" -type d -printf '--nfcxx-dir=%p\n'; })
plan() { ruby scripts/nfcxx-cuda-device.rb "$@" "${facts[@]}" "${pargs[@]}" --compile --out=/work/obj/mul2.o "$src" 2>&1 | grep -v '^\(OUT\|APP\|ENV1\) ' ; }
all=$(plan --phase=all)
joined=$({ plan --phase=prep; plan --phase=emit; plan --phase=finish; })
[ -n "$all" ] && [ "$(printf '%s\n' "$all" | sed 's/\.tmp\.[0-9][0-9]*/.tmp.PID/g')" = "$(printf '%s\n' "$joined" | sed 's/\.tmp\.[0-9][0-9]*/.tmp.PID/g')" ] \
  || { phase_fail=1; echo "FAIL phases: prep, emit and finish do not give the all-phase plan"; }
if [ "$phase_fail" = 0 ]; then echo "phases: prep, emit and finish give the all-phase plan"; fi
fail=$((fail + phase_fail))

echo "$pass passed, $fail failed, $skipped unported"
[ "$fail" = 0 ]
