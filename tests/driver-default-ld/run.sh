#!/bin/bash
# The linker of a link that names none (scripts/nfcxx-default-ld.rb, scripts/nfld-launch.sh, docs/notes/nfld.md): what the
# drivers give the host compiler for each way of naming a linker, and which program the three `ld` of scripts/ run: nfld's
# native build, nfld in Ruby, or the system's linker. The linkers here are stand-ins that say who they are.
here=$(cd "$(dirname "$0")" && pwd -P); repo=$(cd "$here/../.." && pwd -P)
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
pass=0; fail=0
ok() { pass=$((pass + 1)); }
bad() { fail=$((fail + 1)); echo "FAIL $1: $2"; }

# --- NfcxxDefaultLd.apply: ARGV and the environment as the driver goes on with them
apply() {  # apply NAME EXPECTED RUBY-CODE (the code sets argv and env, and may pass names_nfld:)
  local got
  got=$(ruby -r "$repo/scripts/nfcxx-default-ld.rb" -e "d = NfcxxDefaultLd::DEFAULT_DIR; o = NfcxxDefaultLd::OR_LD_DIR
    $3
    puts [argv.join(' '), env['COMPILER_PATH'].to_s.gsub(d, 'DEFAULT').gsub(o, 'OR-LD'), (env['NFCXX_LD_ASKED'] || env['NFCXX_LD']).inspect].join(' | ')" 2>&1)
  if [ "$got" = "$2" ]; then ok; else bad "$1" "$got"; fi
}
apply "no linker named" "a.o -o a | DEFAULT | nil" 'argv = %w[a.o -o a]; env = {}; NfcxxDefaultLd.apply(argv, env)'
apply "COMPILER_PATH is kept after it" "a.o | DEFAULT:/x:/y | nil" 'argv = %w[a.o]; env = { "COMPILER_PATH" => "/x::/y" }; NfcxxDefaultLd.apply(argv, env)'
apply "an empty NFCXX_LD names none" "a.o | DEFAULT | \"\"" 'argv = %w[a.o]; env = { "NFCXX_LD" => "" }; NfcxxDefaultLd.apply(argv, env)'
apply "-fuse-ld=system" "a.o -fuse-ld=system |  | \"system\"" 'argv = %w[a.o -fuse-ld=system]; env = {}; NfcxxDefaultLd.apply(argv, env)'
apply "NFCXX_LD=system" "a.o |  | \"system\"" 'argv = %w[a.o]; env = { "NFCXX_LD" => "system" }; NfcxxDefaultLd.apply(argv, env)'
apply "-fuse-ld=mold" "-fuse-ld=mold a.o |  | \"mold\"" 'argv = %w[-fuse-ld=mold a.o]; env = {}; NfcxxDefaultLd.apply(argv, env)'
apply "a name of the command is not NFCXX_LD (the drivers check that one before they compile)" "a.o -fuse-ld=nosuch |  | nil" 'argv = %w[a.o -fuse-ld=nosuch]; env = {}; NfcxxDefaultLd.apply(argv, env); env = { "NFCXX_LD_ASKED" => env["NFCXX_LD"] }'
apply "a driver that this one started keeps the name" "a.o |  | \"system\"" 'argv = %w[a.o]; env = { "NFCXX_LD_ASKED" => "system" }; NfcxxDefaultLd.apply(argv, env)'
apply "the command before the environment" "a.o -fuse-ld=bfd |  | \"bfd\"" 'argv = %w[a.o -fuse-ld=bfd]; env = { "NFCXX_LD" => "system" }; NfcxxDefaultLd.apply(argv, env)'
apply "the last -fuse-ld=" "-fuse-ld=mold a.o -fuse-ld=system |  | \"system\"" 'argv = %w[-fuse-ld=mold a.o -fuse-ld=system]; env = {}; NfcxxDefaultLd.apply(argv, env)'
apply "-fuse-ld=nfld is the planners'" "a.o -fuse-ld=nfld |  | \"nfld\"" 'argv = %w[a.o -fuse-ld=nfld]; env = {}; NfcxxDefaultLd.apply(argv, env)'
apply "nfcc: -fuse-ld=nfld" "a.o | OR-LD | \"nfld\"" 'argv = %w[a.o -fuse-ld=nfld]; env = {}; NfcxxDefaultLd.apply(argv, env, names_nfld: true)'
apply "nfcc: -fuse-ld=system" "a.o |  | \"system\"" 'argv = %w[-fuse-ld=mold a.o -fuse-ld=system]; env = {}; NfcxxDefaultLd.apply(argv, env, names_nfld: true)'
apply "nfcc: another name stays the host compiler's" "a.o -fuse-ld=mold |  | \"mold\"" 'argv = %w[a.o -fuse-ld=mold]; env = {}; NfcxxDefaultLd.apply(argv, env, names_nfld: true)'
apply "a driver started by one that chose nfld" "a.o | OR-LD:/x | nil" 'argv = %w[a.o]; env = { "COMPILER_PATH" => "#{o}:/x" }; NfcxxDefaultLd.apply(argv, env)'
apply "applied twice" "a.o | DEFAULT | nil" 'argv = %w[a.o]; env = {}; 2.times { NfcxxDefaultLd.apply(argv, env) }'

# --- nfcc gives its host compiler the directory (the stand-in compiler, which is gcc too, writes what it got)
mkdir "$work/ccbin"
cc=$work/ccbin/gcc; printf '#!/bin/sh\nprintf "%%s\\n" "${COMPILER_PATH:-none}" "$*" > "%s/cc.got"\nexit 0\n' "$work" > "$cc"; chmod +x "$cc"
: > "$work/m.o"
nfcc_link() {  # nfcc_link NAME EXPECTED-PATH EXPECTED-ARGS-PATTERN COMMAND... (the host compiler never sees the names it does not know)
  local name=$1 dir=$2 args=$3 got
  shift 3
  rm -f "$work/cc.got"
  (cd "$work" && PATH="$work/ccbin:$PATH" NFCC_HOST_CC="$cc" "$@" >"$work/nfcc.log" 2>&1)
  got=$(tr '\n' '|' < "$work/cc.got" 2>/dev/null)
  case $got in
    *-fuse-ld=system* | *-fuse-ld=nfld*) bad "$name" "$got" ;;
    $dir\|$args\|) ok ;;
    *) bad "$name" "$got $(head -n 3 "$work/nfcc.log")" ;;
  esac
}
unset NFCXX_LD COMPILER_PATH
nfcc_link "nfcc: no linker named" "$repo/scripts/nfld-default" "m.o -o m*" "$repo/nfcc" m.o -o m
nfcc_link "nfcc: -fuse-ld=system" "none" "m.o -o m*" "$repo/nfcc" -fuse-ld=system m.o -o m
nfcc_link "nfcc: NFCXX_LD=system" "none" "m.o -o m*" env NFCXX_LD=system "$repo/nfcc" m.o -o m
nfcc_link "nfcc: -fuse-ld=nfld" "$repo/scripts/nfld-or-ld" "m.o -o m*" "$repo/nfcc" -fuse-ld=nfld m.o -o m
nfcc_link "nfcc: -fuse-ld=bfd" "none" "*-fuse-ld=bfd*" "$repo/nfcc" -fuse-ld=bfd m.o -o m
nfcc_link "nfcc: a compile has it too, and no link reads it" "$repo/scripts/nfld-default" "*" "$repo/nfcc" -c -x assembler /dev/null -o "$work/e.o"

# --- the three ld programs, in a tree of their own: build/mrbbc-scripts/nfld, RUBY and the ld of PATH are stand-ins
tree=$work/tree; mkdir -p "$tree/scripts" "$tree/build/mrbbc-scripts" "$work/bin"
cp -R "$repo/scripts/nfld-bin" "$repo/scripts/nfld-or-ld" "$repo/scripts/nfld-default" "$repo/scripts/nfld-launch.sh" \
  "$repo/scripts/nfcxx-mrbbc-fresh.sh" "$tree/scripts/"
: > "$tree/scripts/nfld.rb"
printf '#!/bin/sh\necho "system $*"\n' > "$work/bin/ld"
printf '#!/bin/sh\necho "cross $*"\n' > "$work/bin/aarch64-linux-gnu-ld"
printf '#!/bin/sh\nshift\necho "ruby $*"\nexit ${STATUS:-0}\n' > "$work/bin/ruby-nfld"
chmod +x "$work/bin/ld" "$work/bin/aarch64-linux-gnu-ld" "$work/bin/ruby-nfld"
native() {  # native fresh|stale|none: the native build as the launcher sees it
  rm -f "$tree/build/mrbbc-scripts/nfld" "$tree/build/mrbbc-scripts/nfld.stamp"
  [ "$1" != none ] || return 0
  printf '#!/bin/sh\n[ "$STATUS" = 3 ] || echo "native $* ${GLIBC_TUNABLES:-}"\n[ -z "$REASON" ] || echo "nfld: $REASON" >&2\nexit ${STATUS:-0}\n' > "$tree/build/mrbbc-scripts/nfld"
  chmod +x "$tree/build/mrbbc-scripts/nfld"
  printf 'nfcxx-mrbbc-stamp 1\ndigest 0 root=%s\nscripts/nfld.rb\n' "$tree" > "$tree/build/mrbbc-scripts/nfld.stamp"
  # (stale: an input newer than the build)
  if [ "$1" = stale ]; then touch -t 203001010000 "$tree/scripts/nfld.rb"; else touch -t 200001010000 "$tree/scripts/nfld.rb"; fi
}
ld() {  # ld NAME EXPECTED-STATUS EXPECTED-OUTPUT DIRECTORY ARGS... (output: standard output, then standard error after " / ")
  local name=$1 want_status=$2 want=$3 dir=$4 out status
  shift 4
  out=$(cd "$work" && PATH="$work/bin:$PATH" RUBY="$work/bin/ruby-nfld" "$tree/scripts/$dir/ld" "$@" 2>"$work/err"); status=$?
  [ ! -s "$work/err" ] || out="$out / $(cat "$work/err")"
  if [ "$status" = "$want_status" ] && [ "$out" = "$want" ]; then ok; else bad "$name" "status $status: $out"; fi
}
unset NFCXX_NFLD_BACKEND NFLD_FALLBACK_LOG COLLECT_GCC GLIBC_TUNABLES STATUS REASON
native fresh
ld "default: the native build" 0 "native a.o -o a glibc.malloc.hugetlb=1" nfld-default a.o -o a
ld "or-ld: the native build" 0 "native a.o -o a glibc.malloc.hugetlb=1" nfld-or-ld a.o -o a
ld "bin: the native build" 0 "native a.o -o a glibc.malloc.hugetlb=1" nfld-bin a.o -o a
export STATUS=3 REASON="unknown option --x"
ld "default: what nfld does not do" 0 "system a.o --x" nfld-default a.o --x
ld "or-ld: what nfld does not do" 0 "system a.o --x" nfld-or-ld a.o --x
ld "bin: what nfld does not do is its status" 3 " / nfld: unknown option --x" nfld-bin a.o --x
export NFLD_FALLBACK_LOG=$work/fallback.log
ld "default: the reason is logged" 0 "system a.o --x" nfld-default a.o --x
[ "$(cat "$work/fallback.log" 2>/dev/null)" = "nfld: unknown option --x" ] && ok || bad "the log's line" "$(cat "$work/fallback.log" 2>&1)"
unset NFLD_FALLBACK_LOG
COLLECT_GCC=/usr/bin/aarch64-linux-gnu-gcc ld "default: the linker beside the compiler that asks" 0 "cross a.o --x" nfld-default a.o --x
export STATUS=1 REASON="undefined symbol f"
ld "default: an error of the link is an error" 1 "native a.o glibc.malloc.hugetlb=1 / nfld: undefined symbol f" nfld-default a.o
unset STATUS REASON
ld "default: the compiler's questions are the system linker's" 0 "system --version" nfld-default --version
ld "bin: the compiler's questions are nfld's" 0 "native --version glibc.malloc.hugetlb=1" nfld-bin --version
GLIBC_TUNABLES=glibc.malloc.arena_max=1 ld "what GLIBC_TUNABLES says comes after" 0 "native a.o glibc.malloc.hugetlb=1:glibc.malloc.arena_max=1" nfld-default a.o
for state in stale none; do
  native $state
  ld "default, native build $state: the system's linker" 0 "system a.o -o a" nfld-default a.o -o a
  ld "or-ld, native build $state: nfld in Ruby" 0 "ruby a.o -o a" nfld-or-ld a.o -o a
  ld "bin, native build $state: nfld in Ruby" 0 "ruby a.o -o a" nfld-bin a.o -o a
  NFCXX_NFLD_BACKEND=ruby ld "default, native build $state, NFCXX_NFLD_BACKEND=ruby: nfld in Ruby" 0 "ruby a.o -o a" nfld-default a.o -o a
  NFCXX_NFLD_BACKEND=mrbbc ld "default, native build $state, NFCXX_NFLD_BACKEND=mrbbc" 1 \
    " / nfld: the native build is missing or stale; run bundle exec ruby scripts/setup-mrbbc-scripts.rb --script=nfld" nfld-default a.o -o a
done
export NFLD_FALLBACK_LOG=$work/fallback2.log
ld "default, no native build: logged" 0 "system a.o" nfld-default a.o
[ "$(cat "$work/fallback2.log" 2>/dev/null)" = "the native build of nfld is missing or stale" ] && ok || bad "the log's line without a build" "$(cat "$work/fallback2.log" 2>&1)"
unset NFLD_FALLBACK_LOG
native fresh
NFCXX_NFLD_BACKEND=ruby ld "default, NFCXX_NFLD_BACKEND=ruby with a fresh build" 0 "ruby a.o" nfld-default a.o
NFCXX_NFLD_BACKEND=other ld "an unknown NFCXX_NFLD_BACKEND" 2 " / nfld: NFCXX_NFLD_BACKEND must be auto, ruby or mrbbc" nfld-default a.o
# no other linker on PATH: the three programs are never the system's
rm "$work/bin/ld"; ln -s "$tree/scripts/nfld-or-ld/ld" "$work/bin/ld"
out=$(cd "$work" && PATH="$work/bin" STATUS=3 REASON="no" /bin/bash "$tree/scripts/nfld-default/ld" a.o 2>&1); status=$?
case "$status $out" in "0 "*) bad "one of the three as the system's" "$out" ;; *) ok ;; esac

echo "driver-default-ld: $pass passed, $fail failed"
[ "$fail" = 0 ]
