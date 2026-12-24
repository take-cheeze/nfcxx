#!/usr/bin/env bash
# Link-time optimization on arm64 macOS (docs/notes/pathb-lto.md, "macOS"): what differs from ELF, that is the objects, the
# linker's map, the archives, what a program exports, and the parts of a module. Needs the Path B harness and QBE.
# tests/lto/run.sh runs it on a Mac.
cd "$(dirname "$0")/../.."
root=$PWD
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
ok() { echo "ok   $1"; }
bad() { echo "FAIL $1"; [ -n "${2:-}" ] && echo "$2" | head -10; fail=1; }
if [ "$(uname -s)" != Darwin ] || [ "$(uname -m)" != arm64 ] || [ ! -x build/qbe/qbe ] || [ ! -x "${PATHB_CPFE:-build/pathb/cmake/bin/cpfe}" ]; then
  echo "skip: arm64 macOS with the Path B harness and QBE"
  exit 0
fi
export NFCXX_BACKEND=pathb
unset NFCXX_LTO
nfcc=$root/nfcc; nfcxx=$root/nfcxx; s=$root/tests/lto/src
has_ir() { size -m "$1" 2>/dev/null | grep -q '__LLVM, __nfcxx_lto)'; }
# calls PROGRAM F G: the calls of G in the function F (names without the underscore)
calls() { objdump -d --no-show-raw-insn "$1" | awk -v f="<_$2>:" '$2 == f { on = 1; next } on && /^$/ { on = 0 } on' | grep -c "bl.*<_$3>"; }
exports() { nm -gU "$1" | grep -q " [TDS] _$2\$"; }
defines() { nm "$1" | grep -q " [TtDdSs] _$2\$"; }
parts() { NFCXX_LTO_PART_MIN=1 NFCXX_LTO_PARTITIONS=3 "$@"; }
export NFCXX_LTO_VERBOSE=1
cd "$tmp"

# --- C: c1.c and c2.c share internal names; c3.o has no IR. (Without the weak pick() that c2.c overrides and the function that
# nothing defines: a plain link refuses both here.)
sed '/weak))/d; /absent/d' "$s/c1.c" > c1.c; cp "$s/c2.c" "$s/c3.c" .
want="c1 8 101 7"
if ! out=$("$nfcc" -O2 -flto -c c1.c -o c1.o 2>&1 && "$nfcc" -O2 -flto -c c2.c -o c2.o 2>&1 && "$nfcc" -O2 -c c3.c -o c3.o 2>&1); then
  bad "C: compile" "$out"; exit 1
fi
has_ir c1.o && has_ir c2.o && ! has_ir c3.o && ok "C: -flto -c stores the IR in the object, a compile without it does not" || bad "C: the IR section"
if out=$("$nfcc" c1.o c2.o c3.o -o plain 2>&1) && [ "$(./plain)" = "$want" ] && [ "$(calls plain main twice)" != 0 ] && ! has_ir plain; then
  ok "C: the objects link without -flto, and the program does not carry the IR"
else bad "C: the objects without -flto" "$out"; fi
if out=$("$nfcc" -flto c1.o c2.o c3.o -o full 2>&1) && [ "$(./full)" = "$want" ] && grep -q 'c2.o: merged' <<<"$out" && ! grep -q 'c3.o' <<<"$out" &&
   [ "$(calls full main twice)" = 0 ] && ! has_ir full; then ok "C: -flto inlines twice() of the other unit into main"
else bad "C: -flto" "$out"; fi
if grep -q ' [1-9][0-9]* definitions made internal' <<<"$out" && ! defines full twice && exports full main && exports full outside; then
  ok "C: what no other file of the link names is internal; main, which only the linker names, is not"
else bad "C: internal definitions" "$out $(nm full)"; fi
if out=$("$nfcc" -flto -rdynamic c1.o c2.o c3.o -o dyn 2>&1) && [ "$(./dyn)" = "$want" ] && exports dyn twice; then ok "C: -rdynamic keeps the program's symbols"
else bad "C: -rdynamic" "$out"; fi
echo _twice > keep.txt; echo _main >> keep.txt
if out=$("$nfcc" -flto -Wl,-exported_symbols_list,keep.txt -Wl,-dead_strip c1.o c2.o c3.o -o list 2>&1) && [ "$(./list)" = "$want" ] && exports list twice && ! exports list pick; then
  ok "C: an export list keeps its symbols"
else bad "C: an export list" "$out"; fi
echo 'int twice(int); int four(void) { return twice(2); }' > c4.c; "$nfcc" -O2 -c c4.c -o c4.o 2>/dev/null
if out=$("$nfcc" -flto c1.o c2.o c3.o c4.o -o ext 2>&1) && [ "$(./ext)" = "$want" ] && exports ext twice; then ok "C: a definition that an object without IR calls stays external"
else bad "C: a definition another object names" "$out"; fi
if out=$("$nfcc" -flto -Wl,-u,_twice c1.o c2.o c3.o -o undef 2>&1) && [ "$(./undef)" = "$want" ] && grep -q 'no definition is made internal (the link option -u)' <<<"$out"; then
  ok "C: an option that names a symbol: nothing is made internal"
else bad "C: -u" "$out"; fi
if out=$("$nfcc" -O2 -flto c1.c c2.c c3.o -o one 2>&1) && [ "$(./one)" = "$want" ] && [ "$(calls one main twice)" = 0 ]; then ok "C: sources and an object in one -flto command"
else bad "C: one command" "$out"; fi
for l in "c1.o c2.o c3.o nothere.o" "c1.o c3.o"; do
  if out=$("$nfcc" -flto $l -o no 2>&1); then bad "C: a link that must fail ($l)" "$out"
  elif grep -q 'the link fails without -flto too' <<<"$out"; then ok "C: a link that fails by itself is reported at once ($l)"
  else bad "C: a failing link ($l)" "$out"; fi
done
if out=$(NFCXX_PATHB_CC=false "$nfcc" -flto c1.o c2.o c3.o -o fb 2>&1) && [ "$(./fb)" = "$want" ] && grep -q 'did not compile' <<<"$out"; then
  ok "C: a merged module that does not compile: the link of the objects as they are"
else bad "C: the fallback" "$out"; fi

# archives, as Apple's ar writes them: a long member name is in the member's data. unused.o, which defines main too, is not taken
echo 'int main(void) { return 9; } int unused_fn(void) { return 1; }' > unused.c; "$nfcc" -O2 -flto -c unused.c -o unused.o 2>/dev/null
cp c2.o a_member_with_a_name_of_many_letters.o
rm -f libc2.a libonly.a; ar rcs libc2.a unused.o a_member_with_a_name_of_many_letters.o; ar rcs libonly.a c2.o
for a in libc2.a "-L. -lc2" libonly.a; do
  if out=$("$nfcc" -flto c1.o c3.o $a -o ar 2>&1) && [ "$(./ar)" = "$want" ] && grep -q '\.a(.*): merged' <<<"$out" && ! grep -q 'unused.o' <<<"$out" &&
     [ "$(calls ar main twice)" = 0 ] && ! defines ar unused_fn; then ok "C: the member that the link takes of an archive is merged ($a)"
  else bad "C: an archive ($a)" "$out"; fi
done
if out=$("$nfcc" -flto c1.o c3.o -Wl,-force_load,libonly.a libonly.a -o fl 2>&1) && [ "$(./fl)" = "$want" ] && ! grep -q 'libonly.a(c2.o): merged' <<<"$out"; then
  ok "C: an archive that -force_load names stays whole"
else bad "C: -force_load" "$out"; fi

# the module in parts and thin. An internal name that crosses a cut is hidden and has a name of its own: c5.o has another helper()
echo 'int helper(int x) { return -x; } int table = 1;' > c5.c; "$nfcc" -O2 -c c5.c -o c5.o 2>/dev/null
if out=$(NFCXX_LTO_INTERNALIZE=0 parts "$nfcc" -flto c1.o c2.o c3.o c5.o -o part 2>&1) && [ "$(./part)" = "$want" ] && grep -q 'generated in [23] parts' <<<"$out" &&
   ! nm -gU part | grep -q '\.lto[0-9]'; then ok "C: the module's code in parts, their names not exported"
else bad "C: parts" "$out $(nm -gU part)"; fi
if out=$("$nfcc" -flto=thin c1.o c2.o c3.o c5.o -o thin 2>&1) && [ "$(./thin)" = "$want" ] && grep -q 'c2.o: compiled with its imports' <<<"$out" &&
   [ "$(calls thin main twice)" = 0 ] && ! nm -gU thin | grep -q '\.lto[0-9]'; then ok "C: -flto=thin inlines across units without merging them"
else bad "C: -flto=thin" "$out"; fi
export NFCXX_LTO_CACHE="$tmp/cache"
if out=$(parts "$nfcc" -flto c1.o c2.o c3.o -o k1 2>&1) && out=$(parts "$nfcc" -flto c1.o c2.o c3.o -o k2 2>&1) && grep -q "code is from the cache" <<<"$out" && [ "$(./k2)" = "$want" ] &&
   "$nfcc" -flto=thin c1.o c2.o c3.o -o k3 2>/dev/null && out=$("$nfcc" -flto=thin c1.o c2.o c3.o -o k4 2>&1) && grep -q '2 from the cache' <<<"$out" && [ "$(./k4)" = "$want" ]; then
  ok "C: a second link takes the module, or thin's units, from the cache"
else bad "C: the cache" "$out"; fi
unset NFCXX_LTO_CACHE

# slim objects
"$nfcc" -O2 -flto -fno-fat-lto-objects -c c1.c -o s1.o 2>/dev/null; "$nfcc" -O2 -flto -fno-fat-lto-objects -c c2.c -o s2.o 2>/dev/null
if out=$("$nfcc" -flto s1.o s2.o c3.o -o slim 2>&1) && [ "$(./slim)" = "$want" ] && grep -q 's2.o: merged' <<<"$out" && ! defines slim twice; then ok "C: slim objects"
else bad "C: slim objects" "$out"; fi
if out=$("$nfcc" s1.o s2.o c3.o -o slimn 2>&1); then bad "C: slim objects linked without -flto" "the link succeeded"
elif grep -q '__nfcxx_slim_object_link_with_flto' <<<"$out"; then ok "C: slim objects do not link without -flto"
else bad "C: slim objects linked without -flto" "$out"; fi

# a library's interface, and with an export list only that
echo 'int secret(int x) { return x * 3; }' > pc.c; echo 'int secret(int); int plugin_api(int x) { return secret(x) + 1; }' > pa.c
echo 'int plugin_api(int); int main(void) { return plugin_api(4); }' > pu.c; echo _plugin_api > api.txt
for f in pa pc; do "$nfcc" -O2 -fPIC -flto -c $f.c -o $f.o 2>/dev/null; done
for m in -flto -flto=thin; do
  out=$("$nfcc" $m -shared pa.o pc.o -o libp.dylib 2>&1); exports libp.dylib secret && exports libp.dylib plugin_api && ok "C: $m -shared keeps the library's interface" || bad "C: $m -shared" "$out"
  out=$("$nfcc" $m -shared pa.o pc.o -Wl,-exported_symbols_list,api.txt -o libp.dylib 2>&1); "$nfcc" pu.c -L. -lp -o pu 2>/dev/null; DYLD_LIBRARY_PATH=. ./pu; got=$?
  # (thin: secret() is another unit's to call, so it stays a symbol, of the library alone)
  [ $got = 13 ] && ! exports libp.dylib secret && { [ $m != -flto ] || ! defines libp.dylib secret; } && ok "C: $m -shared with an export list: the rest is internal" || bad "C: $m -shared with an export list, exit $got" "$out"
done

# thread-local variables of another unit, plain and across the cuts of a module
echo '#include <stdio.h>
extern __thread int tl; __thread int mine = 1; int bump(void); int main(void) { tl += 2; mine += tl; int b = bump(); printf("%d %d %d\n", tl, b, mine); return 0; }' > t1.c
echo '__thread int tl = 5; extern __thread int mine; __attribute__((noinline)) int bump(void) { mine++; return ++tl; }' > t2.c
for f in t1 t2; do "$nfcc" -O2 -flto -c $f.c -o $f.o 2>/dev/null; "$nfcc" -O2 -flto -fno-fat-lto-objects -c $f.c -o s$f.o 2>/dev/null; done
for m in "" -flto -flto=thin parts slim; do
  case $m in
    parts) out=$(parts "$nfcc" -flto t1.o t2.o -o tl 2>&1);;
    slim) out=$("$nfcc" -flto st1.o st2.o -o tl 2>&1);;
    *) out=$("$nfcc" $m t1.o t2.o -o tl 2>&1);;
  esac
  [ "$(./tl)" = "8 8 9" ] && ok "C: a thread-local variable of another unit (${m:-no -flto})" || bad "C: thread-local (${m:-no -flto}): $(./tl)" "$out"
  rm -f tl
done

# --- C++: exceptions, templates, strings; a program's operator new also serves the C++ library, so it stays external
cat > n1.cpp <<'C'
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
int news;
void *operator new(std::size_t n) { ++news; return std::malloc(n); }
void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
std::string longer(std::string s);
int main() { std::string s = longer("a string that does not fit in the object itself"); std::printf("%zu %d\n", s.size(), news > 1); }
C
echo '#include <string>
std::string longer(std::string s) { s.append(200, 45); return s; }' > n2.cpp
# the initializers run in the link'\''s order, also with the module in parts
for i in 1 2 3; do printf '#include <cstdio>\nstatic struct S%d { S%d() { std::printf("%d "); } } s;\nint f%d(int x) { return x + %d; }\n' $i $i $i $i $i > i$i.cpp; done
echo 'int f1(int); int f2(int); int f3(int); int main() { return f1(1) + f2(1) + f3(1) - 9; }' > im.cpp
cp "$s/x1.cpp" "$s/x2.cpp" "$s/x.hpp" "$s"/dv* .
for f in x1 x2 n1 n2 i1 i2 i3 im dv1 dv2; do
  "$nfcxx" -std=c++17 -O2 -flto -c $f.cpp -o $f.o 2>err && "$nfcxx" -std=c++17 -O2 -flto -fno-fat-lto-objects -c $f.cpp -o s$f.o 2>err || bad "C++: compile $f.cpp" "$(cat err)"
done
# modes NAME WANT ARGS OBJECT...: the program of the objects in each mode prints WANT
modes() {
  local name=$1 want=$2 args=$3 m out; shift 3
  for m in "" -flto -flto=thin parts slim; do
    rm -f prog
    case $m in
      parts) out=$(parts "$nfcxx" -flto "$@" -o prog 2>&1);;
      slim) out=$("$nfcxx" -flto "${@/#/s}" -o prog 2>&1);;
      *) out=$("$nfcxx" $m "$@" -o prog 2>&1);;
    esac
    if [ "$(./prog $args 2>&1)" = "$want" ] && { [ -z "$m" ] || [ "$(grep -cE ': (merged|compiled with its imports)$' <<<"$out")" = $# ]; }; then ok "C++: $name (${m:-no -flto})"
    else bad "C++: $name (${m:-no -flto}): $(./prog $args 2>&1 | head -3)" "$out"; fi
  done
}
modes "exceptions, templates and strings" "all checks passed" "" x1.o x2.o
"$nfcxx" -flto x1.o x2.o -o x 2>/dev/null; [ -x x ] && [ "$(calls x main _Z6sum_toi)" = 0 ] && ok "C++: sum_to() of the other unit is inlined into main" || bad "C++: sum_to() is still called"
modes "the program's operator new" "247 1" "" n1.o n2.o
exports prog _Znwm && ok "C++: operator new stays external" || bad "C++: operator new" "$(nm prog | grep Znwm)"
modes "the order of the initializers" "3 1 2 " "" i3.o i1.o i2.o im.o
# virtual calls with one known target, and a class that only dlopen brings
if out=$("$nfcxx" -O2 -shared dvp.cpp -o libdvp.dylib 2>&1 && "$nfcxx" dv1.o dv2.o -o dv 2>&1); then
  modes "virtual calls" "$(./dv "$tmp/libdvp.dylib")" "$tmp/libdvp.dylib" dv1.o dv2.o
else bad "C++: the units with virtual calls" "$out"; fi
# GNU vector helpers: a native object per unit, which the link needs next to the merged module
echo '#include <cstdio>
typedef int v4 __attribute__((vector_size(16)));
int vsum(const int *a, const int *b);
static int scale(int x) { return x * 2; }
int main() { int a[4] = {1, 2, 3, 4}, b[4] = {10, 20, 30, 40}; std::printf("%d\n", vsum(a, b) + scale(1)); }' > v1.cpp
echo 'typedef int v4 __attribute__((vector_size(16)));
static int scale(int x) { return x; }
int vsum(const int *a, const int *b) { v4 c = *(const v4 *)a + *(const v4 *)b; int t[4]; *(v4 *)t = c; return scale(t[0] + t[1] + t[2] + t[3]); }' > v2.cpp
for f in v1 v2; do "$nfcxx" -O2 -flto -c $f.cpp -o $f.o 2>err && "$nfcxx" -O2 -flto -fno-fat-lto-objects -c $f.cpp -o s$f.o 2>>err || bad "C++: compile $f.cpp" "$(cat err)"; done
size -m v2.o | grep -q '__nfcxx_lto_vh)' && ok "C++: the vector helpers are stored" || bad "C++: the vector helpers' section" "$(size -m v2.o)"
modes "GNU vector helpers" 112 "" v1.o v2.o
# --- Path B's Mach-O objects, which the above relies on (.subsections_via_symbols): -dead_strip drops single definitions, but
# not one that is (used), and ld -r keeps the exception tables right
echo '__attribute__((used)) static int kept(int x) { return x + 9; } __attribute__((used)) int kept_var = 4;
int gone(int x) { return x; } int main(void) { return 0; }' > u.c
if out=$("$nfcc" -O2 u.c -Wl,-dead_strip -o u 2>&1) && ./u && defines u kept && defines u kept_var && ! defines u gone; then ok "-dead_strip: an unused definition goes, a (used) one stays"
else bad "-dead_strip" "$out $(nm u)"; fi
# (ld -r of several objects drops the segment with the IR: the joined object is linked as it is, and one of slim objects is refused)
if ld -r x1.o x2.o -o x12.o && out=$("$nfcxx" -flto x12.o -o xr 2>&1) && [ "$(./xr)" = "all checks passed" ] &&
   ld -r sx1.o sx2.o -o sx12.o && ! out=$("$nfcxx" -flto sx12.o -o xs 2>&1) && grep -q '__nfcxx_slim_object_link_with_flto' <<<"$out"; then
  ok "C++: an object joined by ld -r: its exceptions work; one of slim objects does not link"
else bad "C++: an ld -r object" "$out"; fi
# ... and no weak definition is in __bss, where an older linker (Xcode 16) does not merge two of them
echo 'inline int next_id() { static int id; return ++id; } inline int zero; int strong; int main() { return next_id() + zero + strong - 1; }' > z.cpp
if out=$("$nfcxx" -std=c++17 -O2 -c z.cpp -o z.o 2>&1) && ! nm -m z.o | grep -q '__bss) weak' && nm -m z.o | grep -q '__data) weak external _zero' &&
   nm -m z.o | grep -q '__bss) external _strong' && "$nfcxx" z.o -o z && ./z; then ok "C++: a weak object of zeros is in __data"
else bad "C++: a weak object of zeros" "$out $(nm -m z.o)"; fi
exit $fail
