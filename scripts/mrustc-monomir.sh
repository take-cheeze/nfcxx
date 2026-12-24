#!/usr/bin/env bash
# Build a Rust program with mrustc and compile the monomir output with nfcxx's monomir route
# (monomir-to-pathb.rb -> pathb-ssa-build, the SSA route -> QBE; the system cc links).
# The program's own code and the monomorphised generics it uses go through QBE. The rest of the
# standard library is the one mrustc built with gcc (its rlib objects), linked in unchanged.
#   NFCXX_PATHB_SSA_BUILD_BACKEND=auto|ruby|mrbbc  SSA implementation for builds without Ruby cache hooks
#   NFCXX_BACKEND_WORKER=0  no Ruby starts before the frontend ends: an edit build runs the translator and the SSA step
#                     as two processes, not in one worker, and any other build starts the translator after mrustc
#   NFCXX_SSA_JOBS=N  large SSA builds use up to four processes by default (a first build: the module in N parts), 1 for serial
#   NFCXX_LD=lld       choose a linker as in nfcxx (empty selects system cc choice; unset: mold, else lld, where installed)
#   NFCXX_SSA_OBJECT_CACHE=1  experimental per-function objects (Linux x86-64 with NFCXX_CACHE)
#   NFCXX_CACHE=DIR    reuse compiled objects (--cache=DIR, --cache-log=FILE)
#   scripts/mrustc-monomir.sh prog.rs -o prog [mrustc flags...]
#   MRUSTC=<bin>      mrustc binary (default build/mrustc/src/bin/mrustc, from scripts/setup-mrustc.sh; on Linux x86-64
#                     its sibling mrustc-snapshot when built, which starts from a saved image of the bound std)
#   NFCXX_MRUSTC_SNAPSHOT=0  use the ordinary binary; NFCXX_MRUSTC_SNAPSHOT_DIR=<dir> holds the images
#                     (default <MRUSTC_STD>/nfcxx-snapshot)
#   MRUSTC_STD=<dir>  directory with the standard library objects (default build/mrustc/src/output-1.90.0)
#   MRUSTC_NFCC_KEEP=1  keep the intermediate files, for debugging
#   NFCXX_NO_ASM_CACHE=1  with a cache: lower every function, restore none from its kept assembly
#   NFCXX_CACHE_ONESHOT=1  with a cache: a helper process per request, not one for the build
#   MRUSTC_MONOMIR_OWN=1  translate every function of the dump (static), so none comes from the gcc-built std
# The edition defaults to 2021 (pass --edition to override it; mrustc's own default is 2015).
set -euo pipefail
start=$PWD
case $0 in */*) cd "${0%/*}/.." ;; *) cd "$(dirname "$0")/.." ;; esac
root=$PWD
mrustc=${MRUSTC:-$root/build/mrustc/src/bin/mrustc}
# The snapshot compiler takes the same command line and writes the same MIR. It must be
# the build of this very compiler (scripts/setup-mrustc-session.sh makes it after each one).
if [ -z "${MRUSTC:-}" ] && [ "${NFCXX_MRUSTC_SNAPSHOT:-}" != 0 ] && [ -x "$mrustc-snapshot" ] &&
   [ "$mrustc-snapshot" -nt "$mrustc" ]; then
  mrustc=$mrustc-snapshot
fi
std=${MRUSTC_STD:-$root/build/mrustc/src/output-1.90.0}

# The arguments are paths of the caller's directory, so they are made absolute before the cd above has any effect.
src="" out="" extra=() backend=() vectorize=0
while [ $# -gt 0 ]; do
  case $1 in
    -o) out=${2:?-o needs a file}; shift 2 ;;
    --cache=*) NFCXX_CACHE=${1#*=}; shift ;;
    --cache-log=*) export NFCXX_CACHE_LOG=${1#*=}; shift ;;
    -O) vectorize=1; backend=(--vectorize); extra+=("$1"); shift ;;
    *.rs) src=$1; shift ;;
    *) extra+=("$1"); shift ;;
  esac
done
[ -n "$src" ] && [ -n "$out" ] || { echo "usage: scripts/mrustc-monomir.sh prog.rs -o prog [mrustc flags...]" >&2; exit 2; }
case $src in /*) ;; *) src=$start/$src ;; esac
case $out in /*) ;; *) out=$start/$out ;; esac
[ -x "$mrustc" ] && [ -f "$std/libstd.rlib.o" ] || { echo "mrustc-monomir: no mrustc or standard library; run scripts/setup-mrustc.sh" >&2; exit 1; }

# What turns the IL into assembly (PathbCg.used of scripts/pathb-cg.rb): tools/pathb-cg, built here when it is missing or a source is newer
# (a look at the times: no Ruby start), or the QBE that NFCXX_QBE or NFCXX_PATHB_CODEGEN=qbe asks for.
codegen=${NFCXX_QBE:-}
if [ -z "$codegen" ] && [ "${NFCXX_PATHB_CODEGEN:-}" = qbe ]; then
  codegen=$root/build/qbe/qbe
elif [ -z "$codegen" ]; then
  codegen=$root/build/pathb-cg/pathb-cg
  for f in "$root"/tools/pathb-cg/*.cpp "$root"/tools/pathb-cg/*.h; do
    [ "$f" -nt "$codegen" ] || continue   # (true too when there is no executable)
    ruby scripts/pathb-cg.rb --quiet || exit 1
    break
  done
fi

# The path of a command, as `command -v` gives it for a file, in REPLY: the search is done here, since a command
# substitution is a fork and this script asks for four of them at every build.
tool_path() {
  local dir IFS=:
  REPLY=""
  for dir in $PATH; do
    [ -n "$dir" ] || dir=.
    if [ -f "$dir/$1" ] && [ -x "$dir/$1" ]; then REPLY=$dir/$1; return 0; fi
  done
  return 1
}

# A session gives each build an empty directory and removes it itself (NFCXX_BUILD_TMP): no mktemp and rm here.
if [ -n "${NFCXX_BUILD_TMP:-}" ] && [ -d "$NFCXX_BUILD_TMP" ]; then
  tmp=$NFCXX_BUILD_TMP
else
  # One process makes the build's directory and the one of the early frontend, which waits for them (mktemp and mkdir
  # were two, one after the other). mkdir fails when the name is there already, a link too, and then mktemp finds one.
  tmp=${TMPDIR:-/tmp}/nfcxx.$$.${EPOCHREALTIME:-}.$RANDOM$RANDOM
  case $tmp in /*) ;; *) tmp=$start/$tmp ;; esac
  mkdir -m 700 "$tmp" "$tmp/early" 2>/dev/null || { tmp=$(mktemp -d); mkdir "$tmp/early"; }
  # MRUSTC_NFCC_KEEP=1 keeps the intermediate files (the mir, the Path B IR, the QBE) for debugging.
  [ -n "${MRUSTC_NFCC_KEEP:-}" ] || trap 'rm -rf "$tmp"' EXIT
fi

# The linker: mold where it is installed, else lld (the link is of the standard library's objects at every build, and
# mold takes about a fifth less time for it), unless NFCXX_LD says (empty: the system cc's own).
if [[ $OSTYPE == linux* && $HOSTTYPE == x86_64 && -z ${NFCXX_LD+x} ]]; then
  if tool_path mold; then NFCXX_LD=mold; elif tool_path ld.lld; then NFCXX_LD=lld; fi
fi
tool_path cc || true
link_cc=$REPLY
link_out=""
link_ld=${NFCXX_LD:-}

# The cache helper's requests go to one process: the session's (descriptor 6), or this build's own, started at the
# first request. A build that misses asks four times (lookup, probe, store, link-store), and each was a Ruby start.
# (bash 3.2 has no coproc, and NFCXX_CACHE_ONESHOT=1 keeps a process per request.)
cache_in=6 cache_out=6 cache_proc=${NFCXX_MRUSTC_CACHE_SESSION:-}
cache_start() {
  cache_proc=none
  [ -z "${NFCXX_CACHE_ONESHOT:-}" ] && [ "${BASH_VERSINFO[0]}" -ge 4 ] || return 0
  eval 'coproc NFCXX_CACHE_HELPER { exec ruby --disable-gems scripts/mrustc-cache.rb --session; }' || return 0
  # (numbered copies: a coproc's own descriptors are closed in subshells)
  exec 4<&"${NFCXX_CACHE_HELPER[0]}" 5>&"${NFCXX_CACHE_HELPER[1]}" || return 0
  cache_in=4 cache_out=5 cache_proc=own
}

cache_request() {
  [ -n "$cache_proc" ] || cache_start
  if [ "$cache_proc" = none ]; then
    NFCXX_LINK_OUT=$link_out NFCXX_LD=$link_ld NFCXX_LINK_CC=$link_cc \
      ruby --disable-gems scripts/mrustc-cache.rb "$@"
    return
  fi
  # NUL framing preserves spaces, newlines and empty flag values.
  local result
  printf '%s\0' "$#" "${NFCXX_CACHE_LOG:-}" "${MRUSTC_AS:-}" "${MRUSTC_PARTIAL_LD:-}" "$link_out" "$link_ld" "$link_cc" "$@" >&"$cache_out" || return 1
  IFS= read -r result <&"$cache_in" || return 1
  if [ "$1" = probe ]; then
    [ "$result" = hit ]
  elif [ -n "$result" ]; then
    printf '%s\n' "$result"
  fi
}

backend_in=7 backend_out=7
backend_request() {
  local result
  printf '%s\0' "$#" "$@" >&"$backend_out" || return 1
  IFS= read -r result <&"$backend_in" || return 1
  [ "$result" = 0 ]
}

# REPLY: the file where a build leaves what it knows of the source's dump for the next one (scripts/monomir-memo.rb), or
# empty. Its name is made of the source and the flags, of a length that a file system takes. (Two that share it only learn
# less.) Not in a session, whose worker has that in memory.
memo_path() {
  REPLY=""
  [ "${NFCXX_SESSION_MEMO:-}" != 0 ] && [ -z "${NFCXX_BUILD_TMP:-}" ] && [ -n "${cache:-}" ] || return 0
  REPLY="$src ${extra[*]-}"
  REPLY=${REPLY//[^A-Za-z0-9_.-]/_}
  [ ${#REPLY} -le 200 ] || REPLY=${REPLY: -200}
  REPLY=$cache/mrustc/memo/$REPLY
}

# A build that will go through the Ruby stages (a cache directory that a build has filled: an edit) starts the session's
# backend worker for itself, before the frontend: Ruby starts and loads the translator and the SSA step while mrustc
# runs, and both stages then run in that one process, where they were two started one after the other. It keeps nothing
# between builds (no memo) and ends with this one. NFCXX_BACKEND_WORKER=0 gives the two processes back.
backend_start() {
  [ "${NFCXX_BACKEND_WORKER:-}" != 0 ] && [ -z "${NFCXX_MRUSTC_BACKEND_SESSION:-}" ] && [ -n "${cache:-}" ] || return 0
  [ -d "$cache/mrustc/ssa" ] && [ "${NFCXX_PATHB_SSA_BUILD_BACKEND:-auto}" = auto ] || return 0
  [ -z "${NFCXX_CACHE_ONESHOT:-}" ] && [ -z "${NFCXX_SSA_OBJECT_CACHE:-}" ] && [ "${BASH_VERSINFO[0]}" -ge 4 ] || return 0
  tool_path mkfifo && "$REPLY" "$tmp/backend-in" "$tmp/backend-out" 2>/dev/null || return 0
  memo_path
  ( [ "$cache_proc" != own ] || exec 4<&- 5>&-
    NFCXX_SESSION_MEMO=0 NFCXX_MEMO_FILE=$REPLY exec ruby --disable-gems -r"$root/scripts/nfcxx-iseq-cache.rb" \
      "$root/scripts/mrustc-backend-session.rb" <"$tmp/backend-in" >"$tmp/backend-out" ) &
  exec 10>"$tmp/backend-in" 11<"$tmp/backend-out" || return 0
  backend_in=11 backend_out=10
  NFCXX_MRUSTC_BACKEND_SESSION=1
}

# The link of an edit (scripts/mrustc-relink.rb): the worker writes the object into a copy of a program that was linked
# with room for it. relink_ready lets it make the copy while `as` runs, and has no answer; relink fails when the linker has
# to do it (the worker then makes a base that the next build can use, once this one has ended). NFCXX_RELINK=0 turns it off.
link_libs=(-lutil -lrt -lpthread -lm -ldl -lc -lgcc_s -latomic)
relink_on() {
  [ "${NFCXX_RELINK:-}" != 0 ] && [[ $OSTYPE == linux* && $HOSTTYPE == x86_64 ]] && [ -n "${cache:-}" ]
}
relink_ready() {
  relink_on || return 0
  local to=$out
  case $to in /*) ;; *) to=$PWD/$to ;; esac
  set -- relink-ready "$cache/mrustc/base" "$tmp/prog.o" "$to" "$tmp/crates" ${NFCXX_LD:+"-fuse-ld=$NFCXX_LD"} "${link_libs[@]}"
  printf '%s\0' "$#" "$@" >&"$backend_out" && : >"$tmp/relink" || true
}
relink() {
  [ -f "$tmp/relink" ] && backend_request relink "${NFCXX_CACHE_LOG:-}"
}

# Any other build (a first one, or one with no cache directory) starts the translator alone before the frontend, for the
# same reason (scripts/monomir-preload.rb). translator_run: 0 when it translated, 1 when it failed, 2 when it is not there.
translator_ready=""
# Whether this build's translator is the one built with mrbbc (scripts/setup-mrbbc-scripts.rb): it is the faster one in
# several processes, for a compiled SSA step that takes the module in parts, which is a build without a cache directory or
# the first one with it (ssa_compiled). It has the function and assembly caches' hooks, not the object cache's, and its keys
# are Ruby's. (Asked before the frontend ends, so that Ruby does not start for nothing.)
translator_is_compiled=""
translator_compiled() {
  [ -z "$translator_is_compiled" ] || { [ "$translator_is_compiled" = yes ]; return; }
  translator_is_compiled=no
  [ -z "${NFCXX_CACHE:-}" ] || { [ -z "${NFCXX_SSA_OBJECT_CACHE:-}" ] && [ ! -d "$cache/mrustc/ssa" ]; } || return 1
  [ "${NFCXX_PATHB_SSA_BUILD_BACKEND:-auto}" != ruby ] && [ "${NFCXX_SSA_JOBS:-4}" -gt 1 ] 2>/dev/null || return 1
  . "$root/scripts/nfcxx-mrbbc-fresh.sh"
  nfcxx_mrbbc_fresh "$root" "$root/build/mrbbc-scripts/monomir-to-pathb" &&
    nfcxx_mrbbc_fresh "$root" "$root/build/mrbbc-scripts/pathb-ssa-build" && tool_path ld || return 1
  translator_is_compiled=yes
}
translator_start() {
  [ "${NFCXX_BACKEND_WORKER:-}" != 0 ] && [ -z "${NFCXX_MRUSTC_BACKEND_SESSION:-}" ] || return 0
  [ -z "${NFCXX_CACHE_ONESHOT:-}" ] && [ -z "${NFCXX_SSA_OBJECT_CACHE:-}" ] && [ "${BASH_VERSINFO[0]}" -ge 4 ] || return 0
  ! translator_compiled || return 0
  tool_path mkfifo && "$REPLY" "$tmp/translate-in" "$tmp/translate-out" 2>/dev/null || return 0
  ( [ "$cache_proc" != own ] || exec 4<&- 5>&-
    exec ruby --disable-gems -r"$root/scripts/nfcxx-iseq-cache.rb" \
      "$root/scripts/monomir-preload.rb" <"$tmp/translate-in" >"$tmp/translate-out" ) &
  exec 12>"$tmp/translate-in" 13<"$tmp/translate-out" || return 0
  translator_ready=1
}
translator_run() {
  local status
  [ -n "$translator_ready" ] || return 2
  translator_ready=""   # (one request: a build that translates again starts the plain process)
  ( trap '' PIPE; printf '%s\0' "$#" "$@" >&12 ) 2>/dev/null || return 2
  IFS= read -r status <&13 || return 2
  [ "$status" = 0 ]
}

# The program: mrustc writes the monomir dump ($1/prog.mir); the binary it also builds is not used.
# $2 is empty, or exec in a subshell of its own (so that a signal to it is one to mrustc).
run_mrustc() {
  # shellcheck disable=SC2086
  MRUSTC_TARGET_VER=${MRUSTC_TARGET_VER:-1.90} ${2:-} "$mrustc" "$src" -o "$1/prog" -L "$std" --edition 2021 \
    -C codegen-type=monomir ${extra[@]+"${extra[@]}"} >"$tmp/mrustc.log" 2>&1
}
# The frontend runs beside the lookup where that will miss. With a cache directory that nothing has filled it cannot hit
# (and it digests megabytes of toolchain and library for the first time); a source that is newer than the program is an
# edit, and when it hits after all (a file that was only touched, or an edit taken back) frontend_stop ends what was
# started. (In a directory of its own: the lookup of a program with modules looks for prog.mir.)
# (A session has started it before this script: NFCXX_EARLY_FRONTEND is a descriptor that gives its status, and the session
# ends it when this script has done without it.)
early_frontend=""
frontend_start() {
  if [ -n "${NFCXX_EARLY_FRONTEND:-}" ]; then
    early_frontend=session
    backend_start
    translator_start
    return
  fi
  [ -z "${NFCXX_MRUSTC_SESSION_DIR:-}" ] && [ -z "${MRUSTC_NFCC_KEEP:-}" ] || return 0
  [ ! -e "$cache/mrustc" ] || { [ -f "$out" ] && [ "$src" -nt "$out" ]; } || return 0
  [ -d "$tmp/early" ] || mkdir "$tmp/early" || return 0   # (a session's directory is empty)
  # First of all: the build waits for it, and for the others only where they are not up by the time it ends.
  run_mrustc "$tmp/early" exec &
  early_frontend=$!
  [ -n "$cache_proc" ] || cache_start   # (here, not in a substitution's subshell)
  backend_start
  translator_start
}
frontend_stop() {
  [ -n "$early_frontend" ] && [ "$early_frontend" != session ] || return 0
  kill "$early_frontend" 2>/dev/null || true
  wait "$early_frontend" 2>/dev/null || true   # (it writes into the directory that the end of this build removes)
  early_frontend=""
}
compile_frontend() {
  if [ -n "${NFCXX_MRUSTC_SESSION_DIR:-}" ]; then
    local session=$NFCXX_MRUSTC_SESSION_DIR status
    # The session passes its request and result pipes as descriptors 8 and 9.
    if ! printf x >&8 || ! read -r status <&9 || [ "$status" != 0 ]; then
      cat "$session/log" >&2
      exit 1
    fi
    mv "$session/prog.mir" "$tmp/prog.mir"
    return
  fi
  local ok=1 status
  if [ -n "${NFCXX_EARLY_FRONTEND:-}" ]; then
    # (the translator of a build that leaves the session's worker starts beside it, as in frontend_start)
    [ -n "$early_frontend" ] || { backend_start; translator_start; }
    ssa_helper_find
    IFS= read -r status <&"$NFCXX_EARLY_FRONTEND" && [ "$status" = 0 ] || ok=0
    [ ! -f "$tmp/early/prog.mir" ] || mv "$tmp/early/prog.mir" "$tmp/prog.mir"
  elif [ -n "$early_frontend" ]; then
    ssa_helper_find
    wait "$early_frontend" || ok=0
    [ ! -f "$tmp/early/prog.mir" ] || mv "$tmp/early/prog.mir" "$tmp/prog.mir"
  else
    backend_start
    translator_start
    run_mrustc "$tmp" || ok=0
  fi
  [ "$ok" = 1 ] || { cat "$tmp/mrustc.log" >&2; echo "mrustc-monomir: mrustc failed" >&2; exit 1; }
  [ -f "$tmp/prog.mir" ] || { echo "mrustc-monomir: mrustc wrote no mir" >&2; exit 1; }
}

# A session's build with nothing to restore (no cache directory, or one that no build has filled) goes as one outside a
# session does: the compiled SSA step on the module's parts at the same time takes less than the session's worker, which is
# one process. session_learn then says so, and the session gives the worker the dump (it can still be starting), which is
# what the next build finds in it.
session_apart=""
session_leave() {
  [ "${NFCXX_MRUSTC_BACKEND_SESSION:-}" = 1 ] && [ ! -d "${cache:+$cache/mrustc/ssa}" ] || return 0
  [ -z "${NFCXX_SSA_OBJECT_CACHE:-}" ] && [ "${NFCXX_SSA_JOBS:-4}" -gt 1 ] 2>/dev/null || return 0
  [ "${NFCXX_PATHB_SSA_BUILD_BACKEND:-auto}" != ruby ] && [ "${NFCXX_BACKEND_WORKER:-}" != 0 ] || return 0
  . "$root/scripts/nfcxx-mrbbc-fresh.sh"
  nfcxx_mrbbc_fresh "$root" "$root/build/mrbbc-scripts/pathb-ssa-build" || return 0
  NFCXX_MRUSTC_BACKEND_SESSION=""
  session_apart=1
}
session_learn() {
  [ -n "$session_apart" ] && [ -n "${cache:-}" ] && [ -f "$tmp/prog.mir" ] || return 0
  : >"$tmp/learn"
}

cache_state=""
[ -n "${NFCXX_CACHE:-}" ] || session_leave
if [ -n "${NFCXX_CACHE:-}" ]; then
  cache=$NFCXX_CACHE
  case $cache in /*) ;; *) cache=$start/$cache ;; esac
  case ${NFCXX_CACHE_LOG:-} in ""|/*) ;; *) export NFCXX_CACHE_LOG=$start/$NFCXX_CACHE_LOG ;; esac
  if [[ ${NFCXX_SSA_OBJECT_CACHE:-} == 1 && $OSTYPE == linux* && $HOSTTYPE == x86_64 ]] && command -v ld >/dev/null; then
    tool_path as; MRUSTC_AS=$REPLY
    tool_path ld; MRUSTC_PARTIAL_LD=$REPLY
    export MRUSTC_AS MRUSTC_PARTIAL_LD
  fi
  tool_path as || true
  cache_args=("$cache" "$tmp" "$src" "$mrustc" "$std" "$REPLY" "${extra[@]}")
  link_out=$out
  session_leave
  frontend_start
  [ -n "$cache_proc" ] || cache_start   # (here, not in the substitution's subshell)
  cache_state=$(cache_request lookup "${cache_args[@]}") || cache_state=""
  link_out=""
  case $cache_state in hit|hit_linked) frontend_stop ;; esac
  [ "$cache_state" != hit_linked ] || exit 0
fi

# The compiled helper has no cache hooks, so a build that used it leaves the function cache
# empty and the next edit would take the same path. Fill the cache from a copy of the IR,
# in the background: the Ruby helper with its hooks finds the functions already there.
warm_ssa_cache() {
  # (asked for here, in the backend's subshell; started by the driver's last step, warm_start)
  [ -n "$ssa_parts" ] || rm -f "$tmp"/prog.ir.part*.s   # (a part failed and the module went through whole)
  printf '%s\0' "$NFCXX_CACHE" "${ssa[@]}" "${entry[@]}" "$root/scripts/pathb-ssa-build" "$@" >"$tmp/warm" || true
}
# After the link, so that it takes no core from it, and in the build's own directory, which it then removes.
# (A first build whose SSA step had the cache's hooks has no such run, but leaves the memo and the link's base as well.)
warm_start() {
  [ -f "$tmp/warm" ] || { [ -n "$store_key" ] && [ "$cache_state" != hit ] && [ -z "${NFCXX_MRUSTC_BACKEND_SESSION:-}" ]; } || return 0
  local dir=$tmp
  memo_path
  if [ -n "${NFCXX_BUILD_TMP:-}" ]; then
    : >"$tmp/taken"   # (the session does not remove it then)
  else
    trap - EXIT
  fi
  ( unset NFCXX_CACHE_LOG NFCXX_ASM_CACHE
    # (the build's helpers end when the build does, not when this does)
    [ "$cache_proc" != own ] || exec 4<&- 5>&-
    [ ! -e "$dir/translate-in" ] || exec 12>&- 13<&-
    [ -z "${NFCXX_BUILD_TMP:-}" ] || exec 6>&- 7>&-
    fields=()
    [ ! -f "$dir/warm" ] || while IFS= read -r -d '' field; do fields+=("$field"); done <"$dir/warm"
    [ ${#fields[@]} = 0 ] || export NFCXX_CACHE="${fields[0]}"
    # The base for an edit's link (it takes the longest of what the next edit can use, and needs nothing of the rest).
    if relink_on && [ -f "$dir/prog.o" ] && [ -f "$dir/crates" ]; then
      nice ruby --disable-gems -r"$root/scripts/nfcxx-iseq-cache.rb" "$root/scripts/mrustc-relink.rb" \
        "$cache/mrustc/base" "$dir/prog.o" "$dir/crates" ${NFCXX_LD:+"-fuse-ld=$NFCXX_LD"} "${link_libs[@]}" &
    fi
    if [ -f "$dir/warm" ] && [ -f "$dir/asm-keys" ]; then
      # The entries from the helper's own assembly first (one file, or one for each part of a build in parts): that
      # takes a moment, the run below a second. (The run then converts only the functions without an entry; if nothing
      # was stored, it stores.)
      ruby --disable-gems "$root/scripts/pathb-asm-store.rb" "$dir" "$dir/prog.ir" "$dir"/prog*.s ||
        export NFCXX_ASM_CACHE="$dir"
    fi
    # An edit may follow at once: it can use what is there (backend_start looks for this directory), and the memo does not
    # wait for the long run.
    mkdir -p "$cache/mrustc/ssa"
    if [ -n "$REPLY" ] && [ -f "$dir/prog.mir" ]; then
      nice ruby --disable-gems -r"$root/scripts/nfcxx-iseq-cache.rb" "$root/scripts/monomir-memo-learn.rb" "$REPLY" "$dir/prog.mir" &
    fi
    [ ! -f "$dir/warm" ] || nice "${fields[@]:1}" -o "$dir/prog.s" "$dir/prog.ir"
    wait
    rm -rf "$dir" ) </dev/null >/dev/null 2>&1 &
}

# A function the translator left to the assembly cache is in the assembly only if the SSA step appended it (asm-done).
asm_cache_check() {
  [ ! -f "$tmp/asm-done" ] || return 0
  ! grep -qs '^R ' "$tmp/asm-keys"
}

# A backend step failed. If functions came from the assembly cache (an entry removed or damaged between the two
# steps, say), the backend runs once more without it; else the build stops with the step's message.
backend_failed() {
  if grep -qs '^R ' "$tmp/asm-keys"; then
    echo "mrustc-monomir: $1; compiling again without the assembly cache" >&2
    rm -f "$tmp/asm-keys" "$tmp/asm-done"
    unset NFCXX_ASM_CACHE
    export NFCXX_NO_ASM_CACHE=1
    compile_backend
    return
  fi
  echo "mrustc-monomir: $1" >&2
  exit 1
}

# Function and object caching install Ruby hooks in pathb-ssa-build.
# Only replace the standalone SSA invocation, leaving those hooks intact.
# A first build has no cache to take from, and the compiled helper is one process: the translator wrote the module as
# parts (MONOMIR_PARTS), each goes through the helper and the assembler at the same time, and the objects are joined.
# False when a part fails; the whole module then goes through as before.
ssa_parts=""
run_ssa_parts() {
  local exe=$1 p pid ok=1 pids=() objs=()
  shift
  local flags=("${@:1:$#-3}")
  for p in "${part_files[@]}"; do
    ( "$exe" ${flags[@]+"${flags[@]}"} --no-prune -o "$p.s" "$p" &&
      { ! grep -q '_x24_' "$p.s" || sed -i "s/_x24_/\$/g" "$p.s"; } &&
      as "$p.s" -o "$p.o" ) &
    pids+=($!)
    objs+=("$p.o")
  done
  for pid in "${pids[@]}"; do wait "$pid" || ok=0; done
  [ "$ok" = 1 ] && "$part_ld" -r "${objs[@]}" -o "$tmp/prog.o"
}

# Whether this build's SSA step is the compiled helper (asked before the translation, which writes the parts for it).
ssa_compiled() {
  local mode=${NFCXX_PATHB_SSA_BUILD_BACKEND:-auto}
  [ "$mode" != ruby ] && { [ -z "$cache_state" ] || [ "$mode" = mrbbc ] || [ ! -d "$cache/mrustc/ssa" ]; } || return 1
  . "$root/scripts/nfcxx-mrbbc-fresh.sh"
  nfcxx_mrbbc_fresh "$root" "$root/build/mrbbc-scripts/pathb-ssa-build"
}

run_ssa() {
  local mode=${NFCXX_PATHB_SSA_BUILD_BACKEND:-auto} exe=$root/build/mrbbc-scripts/pathb-ssa-build
  local limit=${NFCXX_SSA_BUILD_MRBBC_MAX:-1048576} bytes
  bytes=$(wc -c < "$tmp/prog.ir") || return 1
  case $mode in
    auto|ruby|mrbbc) ;;
    *) echo "NFCXX_PATHB_SSA_BUILD_BACKEND must be auto, ruby or mrbbc" >&2; return 2 ;;
  esac
  if { [ -z "$cache_state" ] || [ "$mode" = mrbbc ] || [ ! -d "$cache/mrustc/ssa" ]; } && [ "$mode" != ruby ] &&
     ! grep -qs '^R ' "$tmp/asm-keys"; then
    . "$root/scripts/nfcxx-mrbbc-fresh.sh"
    if nfcxx_mrbbc_fresh "$root" "$exe"; then
      if [ "$mode" = mrbbc ] || [ "$bytes" -le "$limit" ]; then
        shopt -s nullglob
        local part_files=("$tmp"/prog.ir.part[0-9] "$tmp"/prog.ir.part[0-9][0-9])
        shopt -u nullglob
        if [ ${#part_files[@]} -ge 2 ] && [ -n "$part_ld" ] && run_ssa_parts "$exe" "$@"; then
          ssa_parts=1
          [ -z "$cache_state" ] || [ "$mode" != auto ] || warm_ssa_cache ${backend[@]+"${backend[@]}"}
          return 0
        fi
        if "$exe" "$@"; then
          [ -z "$cache_state" ] || [ "$mode" != auto ] || warm_ssa_cache ${backend[@]+"${backend[@]}"}
          return 0
        fi
        [ "$mode" = auto ] || return 1
      fi
    elif [ "$mode" = mrbbc ]; then
      echo "mrustc-monomir: missing or stale pathb-ssa-build; run scripts/setup-mrbbc-scripts.sh" >&2
      return 1
    fi
  fi
  # The parallel pass also checks the amount of uncached SSA work.
  if [ "$bytes" -ge 262144 ] && [ "${NFCXX_SSA_JOBS:-}" != 1 ]; then
    ssa+=(-r"$root/scripts/pathb-ssa-parallel.rb")
  fi
  "${ssa[@]}" "${entry[@]}" "$root/scripts/pathb-ssa-build" "$@"
}

# ssa_helper: the compiled SSA step for the worker, which has it convert an edit that leaves much to convert
# (scripts/pathb-ssa-apart.rb), or empty. Asked for while the frontend runs.
ssa_helper="" ssa_helper_found=""
ssa_helper_find() {
  [ -z "$ssa_helper_found" ] && [ "${NFCXX_MRUSTC_BACKEND_SESSION:-}" = 1 ] || return 0
  ssa_helper_found=1
  ssa_helper=$root/build/mrbbc-scripts/pathb-ssa-build
  . "$root/scripts/nfcxx-mrbbc-fresh.sh"
  [ "${NFCXX_PATHB_SSA_BUILD_BACKEND:-auto}" = auto ] && nfcxx_mrbbc_fresh "$root" "$ssa_helper" || ssa_helper=""
}

compile_backend() {
  # MRUSTC_MONOMIR_OWN=1: every function of the dump is defined here (static), not only the ones the gcc-built objects lack,
  # so that the translated standard library code runs too (the library crates of scripts/monomir-lib.sh are like that).
  own=(); [ -z "${MRUSTC_MONOMIR_OWN:-}" ] || own=(--linkage /dev/null)
  if [ "${NFCXX_MRUSTC_BACKEND_SESSION:-}" = 1 ]; then
    local tr_fn_cache=0 ssa_fn_cache=0 obj_cache=0
    if [ -n "${NFCXX_CACHE:-}" ] || [ -n "$cache_state" ]; then
      local _nfcxx_cache=${NFCXX_CACHE:-$cache}
      case $_nfcxx_cache in /*) ;; *) _nfcxx_cache=$start/$_nfcxx_cache ;; esac
      export NFCXX_CACHE="$_nfcxx_cache"
      ssa_fn_cache=1
    fi
    if [ -n "$cache_state" ]; then
      if [ "${NFCXX_SSA_OBJECT_CACHE:-}" = 1 ] && [ -n "${MRUSTC_PARTIAL_LD:-}" ]; then
        obj_cache=1
      fi
      if [ -f "$tmp/mir-context" ] && [ -z "${MRUSTC_MONOMIR_OWN:-}" ]; then
        tr_fn_cache=1
      fi
    fi
    ssa_helper_find
    # (the session's compile request turns the assembly cache on with both function caches and no object cache)
    [ -z "${NFCXX_NO_ASM_CACHE:-}" ] || tr_fn_cache=0
    backend_request compile "${backend_err_log:-}" "$vectorize" "${NFCXX_CACHE:-}" "${NFCXX_CACHE_LOG:-}" \
      "$tr_fn_cache" "$ssa_fn_cache" "$obj_cache" "${NFCXX_SSA_JOBS:-}" "${MRUSTC_AS:-}" "${MRUSTC_PARTIAL_LD:-}" "$ssa_helper" \
      "$tmp/prog.mir" "$tmp/prog.ir" "$tmp/prog.s" ${own[@]+"${own[@]}"} -- ${backend[@]+"${backend[@]}"} ||
      { backend_failed "backend session failed"; return; }
    asm_cache_check || { backend_failed "the assembly cache's functions were not appended"; return; }
    # (the worker has undone QBE's escaping of hashed symbols in prog.s and written the crates' list)
    relink_ready
    as "$tmp/prog.s" -o "$tmp/prog.o" || { backend_failed "as failed"; return; }
    shopt -s nullglob
    local parts=("$tmp"/leaf-*.o "$tmp"/parts/*.o)
    shopt -u nullglob
    if [ ${#parts[@]} -gt 0 ]; then
      local start=$EPOCHREALTIME
      "$MRUSTC_PARTIAL_LD" -r "$tmp/prog.o" "${parts[@]}" -o "$tmp/combined.o" || exit 1
      mv "$tmp/combined.o" "$tmp/prog.o" || exit 1
      if [ -n "${NFCXX_CACHE_LOG:-}" ]; then
        local ms=$(( ( ${EPOCHREALTIME/./} - ${start/./} ) / 1000 ))
        echo "mrustc-partial ${#parts[@]} objects ${ms}ms" >>"$NFCXX_CACHE_LOG"
      fi
    fi
    [ -f "$tmp/crates" ] || sed -n 's/^crate "\(.*\)\.mir";$/\1.o/p' "$tmp/prog.mir" > "$tmp/crates" || exit 1
    return
  fi
  local compiler=(ruby --disable-gems -r"$root/scripts/nfcxx-iseq-cache.rb")
  local ssa=("${compiler[@]}") translate=("${compiler[@]}")
  # Reuse per-function SSA/QBE results across edits whenever a cache dir is set.
  if [ -n "${NFCXX_CACHE:-}" ] || [ -n "$cache_state" ]; then
    local _nfcxx_cache=${NFCXX_CACHE:-$cache}
    case $_nfcxx_cache in /*) ;; *) _nfcxx_cache=$start/$_nfcxx_cache ;; esac
    export NFCXX_CACHE="$_nfcxx_cache"
    ssa+=(-r"$root/scripts/pathb-function-cache.rb")
  fi
  if [ -n "$cache_state" ]; then
    if [ "${NFCXX_SSA_OBJECT_CACHE:-}" = 1 ] && [ -n "${MRUSTC_PARTIAL_LD:-}" ]; then
      ssa+=(-r"$root/scripts/pathb-object-cache.rb")
    elif [ -f "$tmp/mir-context" ] && [ -z "${MRUSTC_MONOMIR_OWN:-}" ] && [ -z "${NFCXX_NO_ASM_CACHE:-}" ] &&
         [ "${NFCXX_PATHB_SSA_BUILD_BACKEND:-auto}" != mrbbc ]; then
      # The assembly cache (MonomirAsmCache, PathbAsmCache): both steps find asm-keys in this directory.
      export NFCXX_ASM_CACHE="$tmp"
    fi
    if [ -f "$tmp/mir-context" ] && [ -z "${MRUSTC_MONOMIR_OWN:-}" ]; then
      translate+=("-r$root/scripts/monomir-function-cache.rb")
      if [ "${NFCXX_SSA_OBJECT_CACHE:-}" = 1 ] && [ -n "${MRUSTC_PARTIAL_LD:-}" ]; then
        translate+=("-r$root/scripts/pathb-object-cache.rb")
      fi
    fi
  fi
  # Ruby only consults the bytecode cache for loaded files. Load the entry
  # scripts too, preserving their program name and argument list.
  local entry=(-e 'load($0 = ARGV.shift)' --)
  # Not every generator has xbsf (tools/pathb-cg, an older NFCXX_QBE).
  local scan=0 target=${PATHB_QBE_TARGET:-$(uname -m)}
  if [[ $target == amd64* || $target == x86_64 ]] &&
     printf '%s\n' 'function l $probe(l %x) {' '@start' ' %n =l xbsf %x' ' ret %n' '}' |
       "$codegen" -t amd64_sysv - >/dev/null 2>&1; then
    scan=1
  fi
  # (a first build with the compiled helper: the module in parts, NFCXX_SSA_JOBS of them, four unless it says)
  local part_ld="" part_count=""
  if [ "${NFCXX_SSA_JOBS:-4}" -gt 1 ] 2>/dev/null && ssa_compiled && tool_path ld; then
    part_ld=$REPLY
    part_count=${NFCXX_SSA_JOBS:-4}
    translate+=(-r"$root/scripts/monomir-parallel.rb")
  fi
  local tr_status=0 tr_env=("MONOMIR_PARTS=$part_count" "MRUSTC_MONOMIR_VECTORIZE=$vectorize" "MRUSTC_MONOMIR_BSF=$scan")
  [ -z "${NFCXX_CACHE:-}" ] || tr_env+=("NFCXX_CACHE=$NFCXX_CACHE")
  [ -z "${NFCXX_ASM_CACHE:-}" ] || tr_env+=("NFCXX_ASM_CACHE=$NFCXX_ASM_CACHE")
  local tr_files=("${translate[@]:${#compiler[@]}}")
  # (Ruby has the caches' hooks where they are loaded; the compiled translator, where it is given the directory)
  local tr_cache=""
  [[ " ${translate[*]} " != *"/monomir-function-cache.rb "* ]] || tr_cache=$NFCXX_CACHE
  # (what the compiled translator refuses, Ruby translates, or says why not)
  if [ -n "$part_count" ] && translator_compiled &&
     env "${tr_env[@]}" NFCXX_CACHE="$tr_cache" "$root/build/mrbbc-scripts/monomir-to-pathb" ${own[@]+"${own[@]}"} "$tmp/prog.mir" "$tmp/prog.ir" \
       2>"$tmp/translate.err"; then
    cat "$tmp/translate.err" >&2
  else
    rm -f "$tmp"/prog.ir "$tmp"/prog.ir.part*   # (what a compiled translator that failed half way wrote)
    translator_run "${backend_err_log:-}" "${tr_env[@]}" -- ${tr_files[@]+"${tr_files[@]#-r}"} -- \
      ${own[@]+"${own[@]}"} "$tmp/prog.mir" "$tmp/prog.ir" || tr_status=$?
    if [ "$tr_status" = 2 ]; then
      tr_status=0
      env "${tr_env[@]}" "${translate[@]}" "${entry[@]}" "$root/scripts/monomir-to-pathb.rb" ${own[@]+"${own[@]}"} \
        "$tmp/prog.mir" "$tmp/prog.ir" || tr_status=1
    fi
  fi
  [ "$tr_status" = 0 ] || { backend_failed "monomir-to-pathb failed"; return; }
  # The SSA route (scripts/pathb-ssa-build: IR -> SSA -> the IL -> assembly). Dollar placeholders are
  # normalized by monomir-to-pathb, but keep a no-op-safe sed for old intermediate producers.
  if grep -q '__DOLLAR__' "$tmp/prog.ir"; then sed -i 's/__DOLLAR__/$/g' "$tmp/prog.ir" || exit 1; fi
  run_ssa ${backend[@]+"${backend[@]}"} -o "$tmp/prog.s" "$tmp/prog.ir" ||
    { backend_failed "pathb-ssa-build failed"; return; }
  asm_cache_check || { backend_failed "the assembly cache's functions were not appended"; return; }
  if [ -z "$ssa_parts" ]; then
    if grep -q '_x24_' "$tmp/prog.s"; then sed -i "s/_x24_/\$/g" "$tmp/prog.s" || exit 1; fi   # Undo QBE escaping of hashed symbols.
    as "$tmp/prog.s" -o "$tmp/prog.o" || { backend_failed "as failed"; return; }
  fi

  shopt -s nullglob
  local parts=("$tmp"/leaf-*.o "$tmp"/parts/*.o)
  shopt -u nullglob
  if [ ${#parts[@]} -gt 0 ]; then
    # Report the partial link's share of the build next to the object counts.
    local start=$EPOCHREALTIME
    "$MRUSTC_PARTIAL_LD" -r "$tmp/prog.o" "${parts[@]}" -o "$tmp/combined.o" || exit 1
    mv "$tmp/combined.o" "$tmp/prog.o" || exit 1
    if [ -n "${NFCXX_CACHE_LOG:-}" ]; then
      local ms=$(( ( ${EPOCHREALTIME/./} - ${start/./} ) / 1000 ))
      echo "mrustc-partial ${#parts[@]} objects ${ms}ms" >>"$NFCXX_CACHE_LOG"
    fi
  fi

  sed -n 's/^crate "\(.*\)\.mir";$/\1.o/p' "$tmp/prog.mir" > "$tmp/crates" || exit 1
}

store_key=""
if [ "$cache_state" != hit ]; then
  compile_frontend
  if [ "$cache_state" = frontend ]; then
    link_out=$out
    cache_state=$(cache_request lookup "${cache_args[@]}") || cache_state=""
    link_out=""
    [ "$cache_state" != hit_linked ] || exit 0
  elif [ -n "$cache_state" ] && [ -d "$cache/mrustc/mir" ] && [ -f "$tmp/mir-context" ] &&
       cache_request probe "$cache" "$tmp"; then
    if [ -n "${NFCXX_CACHE_LOG:-}" ]; then
      echo "mrustc-mir hit $cache_state $src" >>"$NFCXX_CACHE_LOG" || true
    fi
    store_key=$cache_state
    cache_state=hit
  fi
fi
if [ "$cache_state" != hit ]; then
  if [ -n "$cache_state" ]; then
    # Never suppress a diagnostic on a later hit. Keep warning-producing
    # compilations out of the cache and forward failures to the caller.
    backend_err_log="$tmp/backend.log"
    (compile_backend) 2>"$tmp/backend.log" || {
      cat "$tmp/backend.log" >&2
      exit 1
    }
    if [ -s "$tmp/backend.log" ]; then
      cat "$tmp/backend.log" >&2
    else
      store_key=$cache_state
    fi
  else
    compile_backend
  fi
fi

# mrustc records the exact crate dependencies in the dump, including non-std crates
# supplied with --extern. Their objects use the same symbols as the monomir output.
crate_objs=()
while IFS= read -r crate; do
  [ -f "$crate" ] || { echo "mrustc-monomir: no crate object $crate" >&2; exit 1; }
  crate_objs+=("$crate")
done < "$tmp/crates"
[ ${#crate_objs[@]} -gt 0 ] || { echo "mrustc-monomir: no crate dependencies in mir" >&2; exit 1; }
# Cache publication rechecks the toolchain and copies the link inputs.
# Both consumers only read these files. Wait for both before cleaning up,
# even on a link failure, and preserve the linker's status.
if [ -n "$store_key" ]; then
  cache_request "$store_key" "${cache_args[@]}" &
  store_pid=$!
fi
# (the object is the cache's after an edit that leaves the dump as it was, a comment's: the worker is there, with no request)
[ "$cache_state" != hit ] || [ -z "${NFCXX_MRUSTC_BACKEND_SESSION:-}" ] || relink_ready
link_status=0
if ! relink; then
  cc ${NFCXX_LD:+"-fuse-ld=$NFCXX_LD"} -o "$out" "$tmp/prog.o" "${crate_objs[@]}" "${link_libs[@]}" || link_status=$?
fi
if [ -n "$store_key" ]; then
  wait "$store_pid" || true
fi
if [ "$link_status" -eq 0 ] && [ -n "${NFCXX_CACHE:-}" ] && [ -n "$cache_state" ]; then
  link_out=$out
  if [ -n "$store_key" ]; then
    cache_request link-store "$cache" "$tmp" "$store_key" || true
  else
    cache_request link-store "${cache_args[@]}" || true
  fi
  link_out=""
fi
session_learn
warm_start
# The program is in its place: the build does not wait for its directory's removal. (A shell that ignores a hangup, so that
# a terminal which closes right after the build leaves no directory.)
if [ "$link_status" -eq 0 ] && [ -n "$(trap -p EXIT)" ]; then
  trap - EXIT
  ( trap '' HUP; exec rm -rf "$tmp" ) </dev/null >/dev/null 2>&1 &
fi
exit "$link_status"
