# Sourced by the three `ld` programs that give nfld to a compiler driver (docs/notes/nfld.md), each of which then calls
# nfld_launch MODE "$@":
#   only     scripts/nfld-bin/ld: nfld, and nothing else
#   or-ld    scripts/nfld-or-ld/ld: nfld, and the system's linker for what nfld does not do (its exit status 3)
#   default  scripts/nfld-default/ld: as or-ld, but only with nfld's native build: when that is missing or stale the
#            system's linker makes the link (the linker in Ruby takes a tenth of a second to start)
# One bash for a link, and no other program before the linker: a small link is a hundredth of a second in all.
# Plain bash 3, so macOS's /bin/bash runs it too.
nfld_scripts=${BASH_SOURCE[0]%/*}
[ "$nfld_scripts" != "${BASH_SOURCE[0]}" ] || nfld_scripts=.
nfld_root=$nfld_scripts/..
. "$nfld_scripts/nfcxx-mrbbc-fresh.sh"

# nfld_system REASON ARG...: the link with the system's linker. The linker beside the compiler that asks
# (aarch64-linux-gnu-gcc: aarch64-linux-gnu-ld), else ld; never one of the three programs above.
nfld_system() {
  local reason=$1 driver=${COLLECT_GCC##*/} names name dir own
  shift
  [ -z "${NFLD_FALLBACK_LOG:-}" ] || printf '%s\n' "${reason%%$'\n'*}" >> "$NFLD_FALLBACK_LOG"
  names=(ld)
  case $driver in *-*-gcc* | *-*-g++* | *-*-c++*) names=("${driver%-g[c+]*}-ld" "${driver%-c++*}-ld" ld) ;; esac
  local IFS=:
  for name in "${names[@]}"; do
    for dir in $PATH /usr/bin; do
      [ -x "$dir/$name" ] && [ ! -d "$dir/$name" ] || continue
      for own in nfld-bin nfld-or-ld nfld-default; do
        [ ! "$dir/$name" -ef "$nfld_scripts/$own/ld" ] || continue 2
      done
      unset IFS
      exec "$dir/$name" "$@"
    done
  done
  echo "nfld: ${reason%%$'\n'*}; and there is no other linker on PATH" >&2
  exit 1
}

nfld_launch() {
  local mode=$1 exe=$nfld_root/build/mrbbc-scripts/nfld backend=${NFCXX_NFLD_BACKEND:-auto} native=0 reason status
  shift
  case $backend in auto|ruby|mrbbc) ;; *) echo 'nfld: NFCXX_NFLD_BACKEND must be auto, ruby or mrbbc' >&2; exit 2 ;; esac
  if [ "$mode" != only ]; then
    # what a compiler driver asks to learn which linker it has: the system's answers
    case " $* " in *" --version "* | *" -v "* | *" -V "* | *" --help "*) nfld_system "$*" "$@" ;; esac
  fi
  if [ "$backend" != ruby ]; then
    if nfcxx_mrbbc_fresh "$nfld_root" "$exe"; then
      native=1
    elif [ "$backend" = mrbbc ]; then
      echo 'nfld: the native build is missing or stale; run bundle exec ruby scripts/setup-mrbbc-scripts.rb --script=nfld' >&2
      exit 1
    elif [ "$mode" = default ]; then
      nfld_system 'the native build of nfld is missing or stale' "$@"
    fi
  fi
  if [ "$mode" = only ]; then
    nfld_exec "$native" "$exe" "$@"
  fi
  # (standard error is read for the reason of a status 3; standard output goes where it went)
  { reason=$(nfld_exec "$native" "$exe" "$@" 2>&1 >&3 3>&-); } 3>&1
  status=$?
  if [ "$status" != 3 ]; then
    [ -z "$reason" ] || printf '%s\n' "$reason" >&2
    exit "$status"
  fi
  nfld_system "$reason" "$@"
}

# nfld_exec NATIVE EXE ARG...: this process becomes the linker
nfld_exec() {
  local native=$1 exe=$2
  shift 2
  if [ "$native" = 1 ]; then
    # malloc asks for transparent huge pages: a large link then takes less than half the page faults (glibc 2.35 and later;
    # docs/notes/nfld.md). What GLIBC_TUNABLES already says comes after, and so wins.
    export GLIBC_TUNABLES="glibc.malloc.hugetlb=1${GLIBC_TUNABLES:+:$GLIBC_TUNABLES}"
    # no io_uring in libuv: the kernel thread that polls its queue (libuv 1.45 to 1.48) takes a processor the link's
    # processes want
    export UV_USE_IO_URING="${UV_USE_IO_URING:-0}"
    exec "$exe" "$@"
  fi
  exec "${RUBY:-ruby}" "$nfld_root/scripts/nfld.rb" "$@"
}
