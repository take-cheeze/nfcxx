#!/usr/bin/env bash
# Link-time optimization for bare-metal C-SKY (docs/notes/pathb-lto.md, "C-SKY"): nfcxx --target=csky -flto on qemu-cskyv2, for
# what the cases of run.sh (CSKY_LTO=MODE) do not have: virtual calls, thread-local and internal variables that cross a cut, a
# weak function that is nowhere, an archive member, a function that only a linker script names, slim objects.
# Needs CSKY_PREFIX and CSKY_QEMU as run.sh does; exits 0 when skipped (1 with CSKY_REQUIRED set).
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
P=${CSKY_PREFIX:-csky-elf-}
Q=${CSKY_QEMU:-qemu-cskyv2}
if ! command -v "${P}g++" >/dev/null || ! "$Q" --version >/dev/null 2>&1; then
	echo "tests/csky lto: skipped (no ${P}g++ or $Q)"
	[ -z "${CSKY_REQUIRED:-}" ] # CI: not having them is a failure
	exit
fi
export CSKY_PREFIX=$P
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp" || exit 1
fail=0
ok() { echo "ok   $1"; }
bad() { echo "FAIL $1"; [ -n "${2:-}" ] && sed 's/^/     /' <<<"$2" | grep -v 'GNU-stack\|NOTE: This' | head -20; fail=1; }

"${P}gcc" -mcpu=ck803 -c "$here/start.S" -o start.o && "${P}gcc" -mcpu=ck803 -Os -c "$here/sys.c" -o sys.o && "${P}gcc" -mcpu=ck803 -Os -c "$here/lock.c" -o lock.o || exit 1
f() { "${P}g++" -mcpu=ck803 -print-file-name="$1"; }
link() { # link OUT "OPTION..." OBJ...
	local out=$1 opts=$2
	shift 2
	# shellcheck disable=SC2086
	NFCXX_LTO_VERBOSE=1 "$root/nfcxx" --target=csky $opts -nostartfiles -nostdlib -Wl,-Ttext-segment=0x10000 -Wl,--no-warn-rwx-segments start.o sys.o lock.o \
		"$(f crti.o)" "$(f crtbegin.o)" "$@" -Wl,--start-group -lstdc++ -lm -lc -lnosys -lgcc -Wl,--end-group "$(f crtend.o)" "$(f crtn.o)" -o "$out" 2>&1
}
run() { timeout 20 "$Q" -cpu ck803 "./$1" 2>&1; }

cat >s.h <<'E'
extern "C" int printf(const char *, ...);
struct Shape { virtual long area(long) const = 0; };
Shape *make(); int next(); long other(long); extern "C" int lib_fn(int); extern "C" int nowhere() __attribute__((weak));
extern __thread int level;
template <class T> T dbl(T x) { return x + x; }
E
cat >a.cpp <<'E'
#include "s.h"
int main() {
  Shape *s = make(); long t = 0;
  for (long i = 0; i < 50; i++) t += s->area(i);
  next(); next();
  printf("%ld %d %d %ld %ld %d\n", t, level, nowhere ? 1 : 0, dbl(4L), other(5), lib_fn(6));
}
E
cat >b.cpp <<'E'
#include "s.h"
struct Square : Shape { long k; constexpr Square(long k) : k(k) {} long area(long x) const override { return x * k; } };
static int priv = 7; static Square square(4); __thread int level = 3; int unused = 9;
__attribute__((noinline)) static int step(int x) { return x + ++priv; }
Shape *make() { return &square; }
int next() { return ++level; }
__attribute__((noinline)) long other(long x) { return step(x) + dbl(x); }
int never_called(int x) { return x * 77; }
extern "C" int only_script(int x) { return x * 5; }
E
echo 'static int calls; extern "C" int lib_fn(int x) { return x + ++calls; }' >l.cpp
want="4900 5 0 8 23 7"
mkdir -p slim
for s in a b l; do
	"$root/nfcxx" --target=csky -Os -flto -c $s.cpp -o $s.o && "$root/nfcxx" --target=csky -Os -flto -fno-fat-lto-objects -c $s.cpp -o slim/$s.o || bad "$s.cpp"
done
"${P}ar" rcs libl.a l.o; "${P}ar" rcs slim/libl.a slim/l.o
out=$(link plain "" a.o b.o libl.a); [ "$(run plain)" = "$want" ] && ok "-flto objects link by their own code" || bad "the objects as they are: $(run plain)" "$out"
has() { # (not nm | grep -q: with pipefail, grep stopping at the match makes nm, and so the pipe, fail)
	local names
	names=$("${P}nm" "$1") || { bad "nm $1"; return 1; }
	grep -qE " $2\$" <<<"$names"
}

has plain '_Z12never_calledi' && has plain unused && ok "the plain link has the unused names" || bad "the plain link lacks the unused names: the checks below would show nothing"
for m in full parts thin; do
	opt=-flto; unset NFCXX_LTO_JOBS NFCXX_LTO_PARTITIONS NFCXX_LTO_PART_MIN
	[ $m = thin ] && opt=-flto=thin
	[ $m = parts ] && export NFCXX_LTO_JOBS=4 NFCXX_LTO_PARTITIONS=3 NFCXX_LTO_PART_MIN=1
	out=$(link $m $opt a.o b.o libl.a); got=$(run $m)
	if [ "$got" = "$want" ] && grep -q '1 virtual calls have one known target' <<<"$out" && [ "$(grep -cE ': (merged|compiled with its imports)$' <<<"$out")" = 3 ] &&
		grep -q 'libl.a(l.o)' <<<"$out" && ! has $m '_Z12never_calledi' && ! has $m unused && { [ $m != parts ] || grep -q 'generated in [23] parts' <<<"$out"; }; then ok "$m"
	else bad "$m: got '$got', want '$want'" "$out"; fi
	out=$(link s$m $opt slim/a.o slim/b.o slim/libl.a); cmp -s $m s$m && ok "$m: slim objects give the same program" || bad "$m: slim objects" "$out"
done
unset NFCXX_LTO_JOBS NFCXX_LTO_PARTITIONS NFCXX_LTO_PART_MIN
if out=$(link sn "" slim/a.o slim/b.o slim/libl.a); then bad "slim objects linked without -flto" "the link succeeded"
elif grep -q '__nfcxx_slim_object_link_with_flto' <<<"$out"; then ok "slim objects do not link without -flto"; else bad "slim objects without -flto" "$out"; fi

# a linker script: the names in it stay, the others are internal as without one; with an INCLUDE nothing is made internal
echo 'SECTIONS { .marker : { LONG(only_script) } } INSERT AFTER .data;' >x.ld
echo 'INCLUDE x.ld' >y.ld
for t in "-T x.ld" "-Tx.ld" "-Wl,-T,x.ld"; do
	out=$(link ld "-flto $t" a.o b.o libl.a)
	[ "$(run ld)" = "$want" ] && has ld only_script && ! has ld '_Z12never_calledi' && ok "linker script ($t)" || bad "linker script ($t)" "$out"
done
out=$(link ld "-flto -T y.ld" a.o b.o libl.a)
[ "$(run ld)" = "$want" ] && has ld only_script && has ld '_Z12never_calledi' && ok "linker script with an INCLUDE: nothing is made internal" || bad "linker script with an INCLUDE" "$out"
# C alone gets no unwind tables, merged or not; with a C++ unit in the module it does
echo 'int sq(int x) { return x * x; }' >d.c
echo 'int printf(const char *, ...); int sq(int); int main(void) { printf("%d\n", sq(7)); return 0; }' >e.c
for s in d e; do "$root/nfcc" --target=csky -Os -flto -c $s.c -o $s.o || bad "$s.c"; done
eh() { "${P}size" -A "$1" | awk '$1 == ".eh_frame" { n = $2 } END { print n + 0 }'; }
link cplain "" d.o e.o >/dev/null
for opt in -flto -flto=thin; do
	out=$(link c $opt d.o e.o)
	[ "$(run c)" = 49 ] && [ "$(grep -cE ': (merged|compiled with its imports)$' <<<"$out")" = 2 ] && [ "$(eh c)" = "$(eh cplain)" ] && ok "C units: no unwind tables ($opt)" || bad "C units ($opt): $(eh c) bytes of tables, $(eh cplain) without -flto" "$out"
done
# units for another CPU do not merge, and link as they are
"$root/nfcxx" --target=csky -mcpu=ck803f -Os -flto -c l.cpp -o lf.o
out=$(link cpu -flto a.o b.o lf.o); [ "$(run cpu)" = "$want" ] && grep -q 'lf.o: left as it is' <<<"$out" && ok "a unit for another CPU is left" || bad "a unit for another CPU" "$out"
# one command that compiles and links
out=$(link one -flto a.cpp b.cpp l.cpp); [ "$(run one)" = "$want" ] && grep -q 'virtual calls' <<<"$out" && ok "sources on the link's command" || bad "sources on the link's command" "$out"
[ $fail = 0 ] && echo "csky lto: all passed" || echo "csky lto: failures"
exit $fail
