#!/usr/bin/env bash
# The drivers in a tree with no build/qbe: tools/pathb-cg is all the code generator Path B needs (docs/notes/pathb-cg.md). C, C++ with
# exceptions, -g, both emitters, scripts/pathb-ssa-build on its own; and what pathb-cg does not compile is an error that says so, not a
# build by gcc. The tree is a copy without 3rd/, with the build/ of this one except qbe: the scripts find the root by their own place.
#   tests/pathb-cg/no-qbe.sh     x86-64 Linux; needs the Path B harness (scripts/setup-pathb.sh)
cd "$(dirname "$0")/../.." || exit 1
repo=$PWD
[ "$(uname -sm)" = "Linux x86_64" ] || { echo "no-qbe: skipped (x86-64 Linux)"; exit 0; }
[ -x "${PATHB_CPFE:-build/pathb/cmake/bin/cpfe}" ] && [ -x build/edg/bin/eccp ] || { echo "no-qbe: skipped (needs scripts/setup-edg.sh, scripts/setup-pathb.sh)"; exit 0; }
ruby scripts/pathb-cg.rb --quiet || exit 1
unset QBE NFCXX_QBE NFCXX_PATHB_CODEGEN NFCXX_BACKEND NFCXX_PATH NFCXX_CACHE
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
tree=$work/tree; mkdir -p "$tree/build"
tar --exclude=./.git --exclude=./build --exclude=./3rd --exclude=./tests --exclude=./docs -cf - . | tar -C "$tree" -xf - || exit 1
ln -s "$repo/3rd" "$tree/3rd"
for f in build/*; do case $f in build/qbe | build/pathb-cg | build/mrustc) ;; *) ln -s "$repo/$f" "$tree/$f" ;; esac; done
cp -rp build/pathb-cg "$tree/build/"   # (a copy: a stale one would be built in place)
fail=0
ok() { echo "ok   $1"; }
bad() { echo "FAIL $1: $(head -c 600 "$work/log")"; fail=1; }
# runs NAME WANT CMD...: the command builds $work/p, and the program prints WANT
runs() { local n=$1 want=$2; shift 2; rm -f "$work/p"
  if "$@" > "$work/log" 2>&1 && [ "$("$work/p")" = "$want" ]; then ok "$n"; else bad "$n"; fi; }
# refuses NAME REGEX CMD...: it fails, says REGEX, and leaves no output
refuses() { local n=$1 re=$2; shift 2; rm -f "$work/p" "$work/p.o"
  if "$@" > "$work/log" 2>&1; then echo "(status 0)" >> "$work/log"; bad "$n"
  elif grep -Eq -- "$re" "$work/log" && [ ! -e "$work/p" ] && [ ! -e "$work/p.o" ]; then ok "$n"; else bad "$n"; fi; }

cat > "$work/a.c" <<'C'
#include <stdio.h>
struct s { int a; double b; };
static double total(struct s *v, int n) { double t = 0; for (int i = 0; i < n; i++) t += v[i].a * v[i].b; return t; }
int main(void) { struct s v[3] = {{1, 1.5}, {2, 2.5}, {3, 0.25}}; printf("%g\n", total(v, 3)); }
C
cat > "$work/e.cpp" <<'C'
#include <cstdio>
#include <stdexcept>
#include <string>
struct D { ~D() { std::printf("d "); } };
[[gnu::noinline]] int f(int x) { D d; if (x > 1) throw std::runtime_error("x" + std::to_string(x)); return x; }
int main() { try { f(1); f(2); } catch (const std::exception &e) { std::printf("%s\n", e.what()); } }
C
runs "nfcc" 7.25 "$tree/nfcc" "$work/a.c" -o "$work/p"
runs "nfcc -O0 -g" 7.25 "$tree/nfcc" -O0 -g "$work/a.c" -o "$work/p"
runs "nfcxx, exceptions" "d d x2" "$tree/nfcxx" "$work/e.cpp" -o "$work/p"
runs "nfcxx -g, exceptions" "d d x2" "$tree/nfcxx" -g "$work/e.cpp" -o "$work/p"
if readelf -S "$work/p" 2> /dev/null | grep -q debug_line; then ok "-g has line tables"; else : > "$work/log"; bad "-g has line tables"; fi

cat > "$work/k.cpp" <<'C'
extern "C" int printf(const char *, ...);
int g(int n) { int s = 0; for (int i = 0; i < n; i++) s += i * i; return s; }
int main() { printf("%d\n", g(10)); }
C
cc_run() { ruby "$tree/scripts/pathb-cc.rb" "$@" -o "$work/p.o" "$work/k.cpp" && cc "$work/p.o" -o "$work/p"; }
runs "pathb-cc" 285 cc_run
runs "pathb-cc --emitter=mruby" 285 cc_run --emitter=mruby
ir_run() { ruby "$tree/scripts/pathb-dump.rb" --ir "$work/k.cpp" > "$work/k.ir" && ruby "$tree/scripts/pathb-ssa-build" -o "$work/k.s" "$work/k.ir" && cc "$work/k.s" -o "$work/p"; }
runs "pathb-ssa-build" 285 ir_run

# a QBE that is asked for, and an error of pathb-cg (here: a tool in its place that takes nothing)
none='no QBE at [^ ]*build/qbe/qbe'
no='pathb-cg: \$f: no such thing'
printf '#!/bin/sh\necho "pathb-cg: \$f: no such thing" >&2\nexit 1\n' > "$work/no"; chmod +x "$work/no"
refuses "NFCXX_PATHB_CODEGEN=qbe needs QBE" "$none.*setup-qbe" env NFCXX_PATHB_CODEGEN=qbe "$tree/nfcxx" "$work/k.cpp" -o "$work/p"
mv "$work/no" "$tree/build/pathb-cg/pathb-cg"
refuses "nfcxx says what is not compiled" "$no" "$tree/nfcxx" "$work/k.cpp" -o "$work/p"
refuses "nfcc says what is not compiled" "$no" "$tree/nfcc" "$work/a.c" -o "$work/p"
refuses "--emitter=mruby says what is not compiled" "$no" ruby "$tree/scripts/pathb-cc.rb" --emitter=mruby -o "$work/p.o" "$work/k.cpp"
[ ! -e "$tree/build/qbe" ] || { echo "FAIL something made build/qbe"; fail=1; }
[ $fail = 0 ] && echo "no-qbe: ok"
exit $fail
