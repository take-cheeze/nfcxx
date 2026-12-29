#!/usr/bin/env bash
# scripts/pathb-fpatch.rb: after each edit of unit.cpp, the program with the patched object prints what a clean build of
# the edited source by g++ prints; edits it cannot patch are built in full. x86-64 and arm64 Linux; needs scripts/setup-pathb.sh
# (or PATHB_CPFE and PATHB_BASE).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
case "$(uname -sm)" in "Linux x86_64" | "Linux aarch64") ;; *) echo "skip: x86-64 and arm64 Linux only"; exit 0 ;; esac
cpfe=${PATHB_CPFE:-$root/build/pathb/cmake/bin/cpfe}
if [ ! -x "$cpfe" ]; then echo "skip: no Path B harness"; exit 0; fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cp "$here/unit.cpp" "$here/main.cpp" "$work"
cd "$work"
g++ -std=c++17 -c main.cpp -o main.o
fail=0

# step NAME EXPECT SED...: applies the edit (to the source of the step before), builds, and compares.
step() {
  local name=$1 expect=$2
  shift 2
  if [ $# -gt 0 ]; then
    cp unit.cpp before.cpp
    sed -i "$@" unit.cpp
    if cmp -s before.cpp unit.cpp; then echo "FAIL $name: the edit changed nothing"; fail=1; return; fi
  fi
  ruby "$root/scripts/pathb-fpatch.rb" --state=state -std=c++17 unit.cpp -o unit.o 2> log
  g++ main.o unit.o -o patched
  g++ -std=c++17 -O0 main.cpp unit.cpp -o clean
  ./patched > patched.out
  ./clean > clean.out
  local how=patch
  if grep -q 'full build' log; then how=full; fi
  if ! cmp -s patched.out clean.out; then
    echo "FAIL $name: output"; diff clean.out patched.out || true; cat log; fail=1
  elif [ "$how" != "$expect" ]; then
    echo "FAIL $name: expected $expect, got $how"; cat log; fail=1
  else
    echo "ok $name ($how)"
  fi
}

step first full
step unchanged patch
step plain-body patch 's/return x + 1;/return x + 41;/'
step statics patch 's/counter += x;/counter += 2 * x;/'
step pruned-callee patch 's/return x + 41;/return rarely(x);/'
step template patch 's/return rarely(x);/return twice(rarely(x)) + (int)twice(1.25);/'
step add-lambda patch 's/return add(2);/auto mul = [](int y) { return y * 9; }; return mul(add(2));/'
step literals patch 's/std::string s = "base";/std::string s = "a longer literal that is new"; s += "!";/'
step constants patch 's/return 1.5;/volatile double v = 2.75; return v * 3.25;/'
step virtual patch 's/return 2; }/return 22; }/'
step catch-body patch 's/return -e;/Trace u{"handler"}; return -e * 2;/'
# (quiet could not throw, and through() has no unwind entry for it: a patch would skip through's destructor)
step now-throws full 's/return x ^ 5;/if (x == 1) throw 9; return x ^ 5;/'
step after-full patch 's/throw 9;/throw 11;/'
step data-changed full 's/table\[3\] = {1, 2, 3}/table[3] = {4, 5, 6}/'
step new-static patch 's/calls++;/static int twice_calls = 5; calls += ++twice_calls;/'
step chain-1 patch 's/return mul(add(2));/return mul(add(3));/'
step chain-2 patch 's/return mul(add(3));/return mul(add(4)) + rarely(0);/'
# (plain char is signed on x86-64 and unsigned on arm64)
step char-sign patch 's/return -e \* 2;/volatile char c = (char)200; return -e * 2 + (c < 0);/'
# (arm64 enters a function with a hidden result through a thunk; the same name, a plain result, must not keep it)
step hidden-result patch 's/std::string s = "a longer literal that is new"; s += "!";/std::string s = "another"; s += "?";/'
# (static and inline change the object's linkage, which the kept assembly's marks would not follow)
step linkage full 's/^double real() {/inline double real() {/'

# Through the driver: nfcxx --patch-state=DIR -c (scripts/nfcxx-body.rb, patched).
cp "$here/unit.cpp" "$here/main.cpp" .
nfcxx=$root/nfcxx
dbuild() { "$nfcxx" --patch-state="$work/ps" "$@" -std=c++17 -c unit.cpp -o unit.o 2> log; }
dcheck() { # NAME WANTED-LOG-TEXT: the program with unit.o prints what g++'s prints, and the log has the text
  g++ main.o unit.o -o patched && g++ -std=c++17 -O0 main.cpp unit.cpp -o clean
  if ! cmp -s <(./patched) <(./clean) || ! grep -q -- "$2" log; then echo "FAIL driver $1"; cat log; fail=1; else echo "ok driver $1"; fi
}
dbuild; dcheck first "full build (no earlier build)"
sed -i 's/return x + 1;/return x + 41;/' unit.cpp
dbuild; dcheck edit "1 to compile"
sed -i 's/return x + 41;/return x + 43;/' unit.cpp
dbuild -MMD; dcheck dep-file "1 to compile"
grep -q unit.cpp unit.d || { echo "FAIL driver: no dependency file"; fail=1; }
dbuild -ffunction-sections; dcheck unsupported-option "in full without it"
dbuild --cache="$work/store"; dcheck with-cache "pathb-fpatch: "
if [ -n "$(ls "$work/store/objects" 2>/dev/null)" ]; then echo "FAIL driver: a patched object was cached"; fail=1; fi
# a source error is reported once, by the front end
cp unit.cpp good.cpp; echo 'int broken(' >> unit.cpp
if "$nfcxx" --backend=pathb --patch-state="$work/ps" -std=c++17 -c unit.cpp -o unit.o 2> log; then echo "FAIL driver: an error compiled"; fail=1
elif [ "$(grep -cE 'errors? detected' log)" != 1 ]; then echo "FAIL driver: error not reported once"; cat log; fail=1; else echo "ok driver error"; fi
cp good.cpp unit.cpp
dbuild; dcheck after-error "pathb-fpatch: "
# -g: after patches the line table is a clean build's, also for the functions that only moved down
lines() { readelf --debug-dump=decodedline "$1" | awk '$2 ~ /^[0-9]+$/ && $3 ~ /^(0x)?[0-9a-f]+$/ { print $1 ":" $2 }' | sort -u; }
gcheck() { # NAME WANTED-LOG-TEXT
  dcheck "$1" "$2"
  "$nfcxx" --patch-state="$work/fresh-$1" -g -std=c++17 -c unit.cpp -o full.o 2> /dev/null
  if [ -z "$(lines full.o)" ] || ! diff <(lines full.o) <(lines unit.o) > lines.diff; then echo "FAIL driver $1: line table"; head lines.diff; fail=1; else echo "ok driver $1 line table"; fi
}
dbuild -g; gcheck g-first "full build"
sed -i 's/return x + 43;/return x + 47;/' unit.cpp
dbuild -g; gcheck g-edit "1 to compile"
sed -i '0,/^struct/s//\n\n\nstruct/' unit.cpp
dbuild -g; gcheck g-moved "moved: line numbers rewritten"
sed -i 's/return x + 47;/\n    return x + 53;/' unit.cpp
dbuild -g; gcheck g-moved-and-edited "1 to compile"
# -fPIC: the patched object links into a shared library without text relocations, and the program using it is right
pcheck() { # NAME WANTED-LOG-TEXT
  dbuild -fPIC
  if g++ -shared -Wl,-z,text unit.o -o libunit.so && g++ main.o libunit.so -Wl,-rpath,"$work" -o patched && g++ -std=c++17 -O0 main.cpp unit.cpp -o clean &&
     cmp -s <(./patched) <(./clean) && grep -q -- "$2" log; then echo "ok driver $1"; else echo "FAIL driver $1"; cat log; fail=1; fi
}
pcheck pic-first "full build"
sed -i 's/return x + 53;/return x + 59;/' unit.cpp
pcheck pic-edit "1 to compile"
sed -i 's/counter += x;/counter += 3 * x; static int seen; seen += x; counter += seen;/' unit.cpp
pcheck pic-new-static "to compile of"
exit $fail
