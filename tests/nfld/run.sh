#!/usr/bin/env bash
# nfld (scripts/nfld.rb, docs/notes/nfld.md): programs linked by it and by the system's ld print the same; what it does not take
# is an error; the native build, when it is fresh, writes the same bytes as Ruby.   bash tests/nfld/run.sh
# NFLD_REQUIRE_NATIVE=1: a missing native build is a failure.
set -u
here=$(cd "$(dirname "$0")" && pwd -P); repo=$(cd "$here/../.." && pwd -P)
[ "$(uname -sm)" = "Linux x86_64" ] || { echo "nfld: skipped (Linux x86-64 only)"; exit 0; }
work=$(mktemp -d "${TMPDIR:-/tmp}/nfld.XXXXXX"); trap 'rm -rf "$work"' EXIT
cd "$work" || exit 1
pass=0; fail=0
ok() { pass=$((pass + 1)); }
bad() { fail=$((fail + 1)); echo "FAIL $*"; }
export NFCXX_NFLD_BACKEND=ruby
nfld=(-B "$repo/scripts/nfld-bin" -static)
echo 'int main(void) { return 0; }' > probe.c
gcc -static -o probe probe.c 2> /dev/null || { echo "nfld: skipped (no static C library)"; exit 0; }

# same NAME DRIVER OBJECTS...: linked twice, run twice
same() {
  local name=$1 driver=$2; shift 2
  "$driver" -static -o ref "$@" || { bad "$name: the system's linker"; return; }
  "$driver" "${nfld[@]}" -o new "$@" || { bad "$name: nfld"; return; }
  ./ref > ref.out 2>&1; local want=$?
  ./new > new.out 2>&1; local got=$?
  if [ "$want" = "$got" ] && cmp -s ref.out new.out; then ok; else bad "$name: exit $got, expected $want"; diff ref.out new.out | head -5; fi
}
compilers=(g++); command -v clang++ > /dev/null && compilers+=(clang++)
for cxx in "${compilers[@]}"; do
  for flags in "-O0" "-O2 -g" "-O2 -fPIC -ffunction-sections -fdata-sections" "-O1 -fno-pic -mcmodel=medium"; do
    # shellcheck disable=SC2086
    "$cxx" $flags -c -o main.o "$here/main.cpp" && "$cxx" $flags -c -o other.o "$here/other.cpp" || { bad "$cxx $flags: compile"; continue; }
    same "$cxx $flags" "$cxx" main.o other.o
  done
done
for flags in "" "-fcommon -O2 -fPIC"; do
  for i in 1 2 3; do gcc -w -std=gnu89 -DPART=$i -c -o "part$i.o" "$here/lib.c" || bad "compile part $i"; done
  rm -f libparts.a; ar rcs libparts.a part1.o part2.o part3.o
  # shellcheck disable=SC2086
  gcc $flags -c -o archive.o "$here/archive.c" || bad "compile archive.c"
  same "archive $flags" gcc archive.o -L. -lparts
done
grep -q '^1 99 -1 0$' new.out || bad "archive: a weak reference read a member"

# the native build: the same bytes
. "$repo/scripts/nfcxx-mrbbc-fresh.sh"
if nfcxx_mrbbc_fresh "$repo" "$repo/build/mrbbc-scripts/nfld"; then
  "${compilers[0]}" "${nfld[@]}" -o out main.o other.o && mv out ruby.out
  NFCXX_NFLD_BACKEND=mrbbc "${compilers[0]}" "${nfld[@]}" -o out main.o other.o
  if cmp ruby.out out; then ok; else bad "the native build writes other bytes"; fi
elif [ -n "${NFLD_REQUIRE_NATIVE:-}" ]; then
  bad "no fresh native build (bundle exec ruby scripts/setup-mrbbc-scripts.rb --script=nfld)"
fi

# refuses MESSAGE ARGS...: an error with this text, exit 1, and no output file
refuses() {
  local want=$1; shift
  rm -f e; ruby "$repo/scripts/nfld.rb" -o e "$@" > err 2>&1; local rc=$?
  if [ "$rc" = 1 ] && [ ! -e e ] && grep -qF -- "$want" err; then ok; else bad "nfld $*: exit $rc, expected: $want"; head -3 err; fi
}
echo 'extern int missing(void); void _start(void) { missing(); }' > u.c; gcc -c u.c
echo 'int twice = 1; void _start(void) {}' > t1.c; echo 'int twice = 2;' > t2.c; gcc -c t1.c t2.c
gcc -shared -fPIC -o s.so t2.c; echo 'VERSION { x; }' > script; ar rcS noindex.a t2.o; head -c 200 t1.o > cut.o
gcc -m32 -c -o m32.o t2.c 2> /dev/null && refuses "not a file for little-endian x86-64" t1.o m32.o
refuses "undefined symbol missing, used in u.o(.text)" u.o
refuses "duplicate symbol twice: t1.o and t2.o" t1.o t2.o
refuses "a shared library, which nfld does not link yet" t1.o s.so
refuses "-shared: not supported yet" -shared t1.o
refuses "-pie: only static executables" -pie t1.o
refuses "unknown option --frobnicate" --frobnicate t1.o
refuses "cannot find -lnosuch" t1.o -lnosuch
refuses "cannot open none.o" none.o
refuses "neither an object" script
refuses "the archive has no index" t1.o noindex.a
refuses "cut.o:" cut.o
refuses "undefined symbol start_here: the program has no entry" -e start_here t2.o

# a response file with quotes, --whole-archive, -s
mkdir "a dir"; cp t1.o "a dir/t1.o"; printf -- '-s "a dir/t1.o" --whole-archive\nlibw.a --no-whole-archive -o rsp' > args
echo 'int whole_marker = 3;' > w.c; gcc -c w.c; ar rcs libw.a w.o
ruby "$repo/scripts/nfld.rb" @args && [ -x rsp ] && ! readelf -SW rsp | grep -q symtab && ok || bad "response file"
ruby "$repo/scripts/nfld.rb" -o whole t1.o --whole-archive libw.a && nm whole | grep -q ' D whole_marker' && ok || bad "--whole-archive"

echo "nfld: $pass passed, $fail failed"
[ "$fail" = 0 ]
