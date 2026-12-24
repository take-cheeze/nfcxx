#!/usr/bin/env bash
# Link-time optimization for Windows x64 (docs/notes/pathb-lto.md, "Windows x64"): what the corpus of run.sh --lto=MODE does not have.
# Each program is linked by scripts/pathb-lto.rb --run in the three modes (merged, merged and cut into parts, thin) and run under Wine.
#   - an internal variable, also a thread-local one, that crosses a cut, next to a g++ object's variable of the same name
#   - an inline function's static that a g++ object has too, an archive member, exceptions, virtual calls
#   - a DLL that exports all, and one with a .def file whose export has another name than the function
# Usage: tests/pathb-windows/lto.sh      SKIP (exit 0) without MinGW-w64, Wine or the front end's mingw64 target;
# PATHB_WINDOWS_REQUIRE=1: a failure instead.
set -uo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
cxx=x86_64-w64-mingw32-g++
skip() {
  [ "${PATHB_WINDOWS_REQUIRE:-0}" = 1 ] && { echo "FAIL pathb-windows lto: $1 (PATHB_WINDOWS_REQUIRE=1)"; exit 1; }
  echo "SKIP pathb-windows lto: $1"; exit 0
}
command -v $cxx > /dev/null || skip "$cxx not found"
wine=${WINE:-}
for w in wine wine64 /usr/lib/wine/wine64; do [ -n "$wine" ] || ! command -v "$w" > /dev/null || wine=$w; done
[ -n "$wine" ] || skip "wine not found"
[ -x build/pathb/cmake/bin/cpfe ] && [ -x build/qbe/qbe ] || skip "no Path B front end or QBE"
tmp=$(mktemp -d)
run_wine() { env -i PATH=/usr/local/bin:/usr/bin:/bin HOME="$tmp" WINEPREFIX="$tmp/wineprefix" WINEDEBUG=-all timeout -k 5 60 "$wine" "$@" 2> /dev/null | tr -d '\r'; }
cleanup() {
  env -i PATH=/usr/local/bin:/usr/bin:/bin:/usr/lib/wine HOME="$tmp" WINEPREFIX="$tmp/wineprefix" wineserver -k > /dev/null 2>&1
  rm -rf "$tmp"
}
trap cleanup EXIT
fail=0
ok() { echo "ok   $1"; }
bad() { echo "FAIL $1"; [ -n "${2:-}" ] && sed 's/^/     /' <<< "$2" | head -20; fail=1; }
cd "$tmp" || exit 1

cat > w.h <<'E'
#include <cstdio>
#include <stdexcept>
inline int &shared_static() { static int n; return n; }
struct Shape { virtual ~Shape() {} virtual long long area(long long) const = 0; };
Shape *make(long long k);
long long sum_to(long long n); int guarded(int x); int tls_next(); int count_next(); int other_count(); int gnu_static(); int lib_fn(int);
E
cat > main.cpp <<'E'
#include "w.h"
int main() {
  Shape *s = make(3); long long t = 0;
  for (long long i = 0; i < 100; i++) t += s->area(i) & 7;
  delete s;
  shared_static() = 4;
  int a = tls_next(), b = tls_next(), c = count_next(), d = count_next();
  int o = other_count(), g = gnu_static(), l = lib_fn(1), e = guarded(1);
  std::printf("%lld %lld %d %d %d %d %d %d %d %d\n", t, sum_to(100), guarded(0), e, a + b, c + d, o, g, l, lib_fn(2));
}
E
cat > impl.cpp <<'E'
#include "w.h"
static thread_local int level = 10;
static int counter = 20;
__attribute__((noinline)) static int bump(int &x) { return ++x; }
__attribute__((noinline)) int tls_next() { return bump(level); }
__attribute__((noinline)) int count_next() { return bump(counter); }
static int helper(int n) { return n * 2; }
long long sum_to(long long n) { long long s = 0; for (int i = 0; i <= n; i++) s += helper(i); return s; }
struct Square : Shape { long long k; Square(long long k) : k(k) {} long long area(long long x) const override { return x * k; } };
Shape *make(long long k) { return new Square(k); }
__attribute__((noinline)) static void thrower(int x) { if (x) throw std::runtime_error("boom"); }
int guarded(int x) { try { thrower(x); } catch (const std::exception &e) { return e.what()[0]; } return 0; }
E
printf '#include "w.h"\nint counter = 1000; extern thread_local int level; thread_local int level = 2000;\nint *volatile where = &counter;\nint other_count() { return ++*where + ++level; }\nint gnu_static() { return ++shared_static(); }\n' > gnu.cpp
printf '#include "w.h"\nstatic int calls;\nint lib_fn(int x) { return x + ++calls; }\n' > lib.cpp
want="346 10100 0 98 23 43 3002 5 2 4"
$cxx -O1 -c gnu.cpp -o gnu.o && $cxx -O1 main.cpp impl.cpp lib.cpp gnu.o -static -o ref.exe || { bad "the reference by g++"; exit 1; }
got=$(run_wine ref.exe); [ -n "$got" ] || skip "$wine cannot run a program here"
[ "$got" = "$want" ] || { bad "g++'s program gives '$got', the test wants '$want'"; exit 1; }
cc() { "$root/scripts/pathb-cc.rb" --target=mingw64 --lto "$@"; }
if ! cc -c lib.cpp -o lib.o 2> log; then grep -qi mingw64 log && skip "this front end has no mingw64 target"; bad "lib.cpp" "$(cat log)"; exit 1; fi
cc -c main.cpp -o main.o & cc -c impl.cpp -o impl.o & wait
x86_64-w64-mingw32-ar rcs libw.a lib.o

$cxx main.o impl.o gnu.o libw.a -static -o plain.exe && [ "$(run_wine plain.exe)" = "$want" ] && ok "--lto objects link by their own code, with a g++ object that has the same inline static" || bad "the objects as they are"
$cxx main.o impl.o gnu.o libw.a -static -o plain.exe && x86_64-w64-mingw32-objdump -h plain.exe | grep -q 'nfcxx' && bad "the IR is in the program" || ok "the IR is not in the program"

link() {   # MODE ARG...
  local m=$1; shift
  case $m in
    merged) NFCXX_LTO_VERBOSE=1 NFCXX_LTO_PARTITIONS=0 ruby "$root/scripts/pathb-lto.rb" --run -- $cxx "$@" 2>&1 ;;
    parts) NFCXX_LTO_VERBOSE=1 NFCXX_LTO_JOBS=4 NFCXX_LTO_PARTITIONS=4 NFCXX_LTO_PART_MIN=1 ruby "$root/scripts/pathb-lto.rb" --run -- $cxx "$@" 2>&1 ;;
    thin) NFCXX_LTO_VERBOSE=1 NFCXX_LTO_MODE=thin ruby "$root/scripts/pathb-lto.rb" --run -- $cxx "$@" 2>&1 ;;
  esac
}
for m in merged parts thin; do
  out=$(link $m main.o impl.o gnu.o libw.a -static -o $m.exe); got=$(run_wine $m.exe)
  if [ "$got" = "$want" ] && [ "$(grep -cE ': (merged|compiled with its imports)$' <<< "$out")" = 3 ] && grep -q 'libw.a(lib.o)' <<< "$out" &&
     grep -qE '[1-9][0-9]* (virtual calls have one known target)' <<< "$out" && { [ $m != parts ] || grep -q 'generated in [2-4] parts' <<< "$out"; }; then ok "$m: a program with an archive member and a g++ object"
  else bad "$m: got '$got', want '$want'" "$out"; fi
done

# slim objects (-fno-fat-lto-objects): the IR and the symbols, no code; the same program as from the fat ones
mkdir -p slim && for f in main impl lib; do cc --lto-slim -c $f.cpp -o slim/$f.o & done; wait
x86_64-w64-mingw32-ar rcs slim/libw.a slim/lib.o
if x86_64-w64-mingw32-objdump -d slim/impl.o | grep -q 'call'; then bad "a slim object has code"; else ok "slim objects: $(cat slim/*.o | wc -c) bytes, the fat ones $(cat main.o impl.o lib.o | wc -c)"; fi
for m in merged parts thin; do
  out=$(link $m slim/main.o slim/impl.o gnu.o slim/libw.a -static -o s$m.exe); got=$(run_wine s$m.exe)
  # (the date in the header differs: the sections are compared)
  if [ "$got" = "$want" ] && [ "$(x86_64-w64-mingw32-objdump -s $m.exe | tail -n +4 | cksum)" = "$(x86_64-w64-mingw32-objdump -s s$m.exe | tail -n +4 | cksum)" ]; then ok "$m: slim objects link to the program the fat ones give"
  else bad "$m: slim objects: got '$got', want '$want'" "$out"; fi
done
out=$(link merged slim/main.o impl.o gnu.o libw.a -static -o s1.exe); [ "$(run_wine s1.exe)" = "$want" ] && ok "slim and fat objects in one link" || bad "slim and fat objects in one link" "$out"
cc --lto-slim --no-fp -c lib.cpp -o alone.o; out=$(link merged slim/main.o slim/impl.o gnu.o alone.o -static -o s2.exe)
[ "$(run_wine s2.exe)" = "$want" ] && grep -q 'alone.o: compiled alone' <<< "$out" && ok "a slim object with other code options is compiled alone" || bad "a slim object alone" "$out"
if out=$($cxx slim/main.o slim/impl.o gnu.o slim/libw.a -static -o s3.exe 2>&1); then bad "slim objects linked without the link step" "the link succeeded"
elif grep -q '__nfcxx_slim_object_link_with_flto' <<< "$out"; then ok "slim objects do not link without the link step"; else bad "slim objects without the link step" "$out"; fi

# a DLL: its exports stay
printf 'static int hidden(int x) { return x * 3; }\nint inner(int);\nextern "C" int api(int x) { return hidden(x) + inner(x); }\n' > d1.cpp
printf 'int inner(int x) { return x + 1; }\nextern "C" int api2(int x) { return x - 1; }\n' > d2.cpp
printf 'EXPORTS\n  renamed = api2\n  api\n' > d.def
printf '#include <cstdio>\nextern "C" int api(int); extern "C" int EXTRA(int);\nint main() { std::printf("%%d %%d\\n", api(5), EXTRA(5)); }\n' > use.cpp
cc -c d1.cpp -o d1.o; cc -c d2.cpp -o d2.o; cc --lto-slim -c d1.cpp -o slim/d1.o; cc --lto-slim -c d2.cpp -o slim/d2.o
exports() { x86_64-w64-mingw32-objdump -p "$1" | sed -n '/^\[Ordinal\/Name Pointer\]/,/^$/p' | awk 'NF > 1 && /\[ *[0-9]+\]/ { print $NF }' | sort | tr '\n' ' '; }
$cxx -shared d1.o d2.o -static -o p.dll; $cxx -shared d1.o d2.o d.def -static -o pdef.dll
for m in merged parts thin; do
  out=$(link $m -shared d1.o d2.o -static -o x.dll); out2=$(link $m -shared d1.o d2.o d.def -static -o y.dll)
  $cxx -DEXTRA=api2 use.cpp x.dll -static -o ux.exe; $cxx -DEXTRA=renamed use.cpp y.dll -static -o uy.exe
  if [ "$(run_wine ux.exe) $(run_wine uy.exe)" = "21 4 21 4" ] && [ "$(exports x.dll)" = "$(exports p.dll)" ] && [ "$(exports y.dll)" = "$(exports pdef.dll)" ] &&
     [ "$(grep -c ': merged$' <<< "$out"$'\n'"$out2")" = 4 ]; then ok "$m: DLLs, one with a .def file: $(exports y.dll)"
  else bad "$m: DLLs: '$(run_wine ux.exe)' '$(run_wine uy.exe)', plain exports $(exports p.dll)/ $(exports pdef.dll), exports $(exports x.dll)/ $(exports y.dll)" "$out
$out2"; fi
done
out=$(link merged -shared slim/d1.o slim/d2.o -static -o z.dll); $cxx -DEXTRA=api2 use.cpp z.dll -static -o uz.exe
[ "$(run_wine uz.exe)" = "21 4" ] && [ "$(exports z.dll)" = "$(exports p.dll)" ] && ok "a DLL of slim objects" || bad "a DLL of slim objects: exports $(exports z.dll)" "$out"
[ $fail = 0 ] && echo "pathb-windows lto: all passed" || echo "pathb-windows lto: failures"
exit $fail
