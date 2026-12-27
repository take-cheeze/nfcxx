# Sourced by the launchers of the driver's compiled helpers (scripts/nfcxx-sanitize, nfcxx-emit-hip, nfcxx-state-records).
# nfcxx_mrbbc_fresh ROOT EXE: EXE is built and fresh, the rule of NfcxxMrbbc.stamp_fresh? (scripts/nfcxx-mrbbc.rb): EXE has
# its stamp (EXE.stamp, written by scripts/setup-mrbbc-scripts.rb), it was built in ROOT, and no input the stamp lists is gone or newer than EXE.
# Plain bash 3 (no mapfile), so macOS's /bin/bash runs it too; the stamp is read in one go ($(<...)), not line by line.
nfcxx_mrbbc_fresh() {
  local root=$1 exe=$2 path IFS=$'\n'
  [ -x "$exe" ] && [ -f "$exe.stamp" ] || return 1
  local lines
  case $- in *f*) lines=($(<"$exe.stamp")) ;; *) set -f; lines=($(<"$exe.stamp")); set +f ;; esac
  [ "${#lines[@]}" -ge 2 ] && [ "${lines[0]}" = "nfcxx-mrbbc-stamp 1" ] || return 1
  case ${lines[1]} in "digest "*) ;; *) return 1 ;; esac
  case ${lines[1]} in *" root="*) [ "${lines[1]#* root=}" -ef "$root" ] || return 1 ;; esac
  unset "lines[0]" "lines[1]"             # (bash 3 makes one word of "${lines[@]:2}" when IFS has no space)
  for path in "${lines[@]}"; do
    case $path in /*) ;; *) path=$root/$path ;; esac
    [[ -e $path && ! $path -nt $exe ]] || return 1   # (one [[ is a third faster than two [ over the hundred inputs)
  done
}
