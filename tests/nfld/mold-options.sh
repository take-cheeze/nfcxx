#!/usr/bin/env bash
# Options that mold takes: each changes the output as it says, and what the program prints stays.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
nfld=$here/../../scripts/nfld-bin
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
passed=0 failed=0
check() { if eval "$2" > /dev/null 2>&1; then passed=$((passed + 1)); else failed=$((failed + 1)); echo "FAIL $1"; fi }
cat > a.c <<'C'
#include <stdio.h>
__attribute__((section("mysec"), used)) static int item = 7;
extern int __start_mysec[], __stop_mysec[];
static int helper(int x) { return x + __start_mysec[0]; }
int main(void) { printf("%d %d\n", helper(1), (int)(__stop_mysec - __start_mysec)); return 0; }
C
gcc -c -O0 -ffunction-sections a.c -o a.o || exit 1
link() { gcc -B "$nfld" a.o -o p "$@" 2> err && [ "$(./p)" = "8 1" ]; }
check "a plain link" 'link && readelf -sW p > r && grep -q " LOCAL .* helper$" r'
check "-x drops local symbols" 'link -Wl,-x && readelf -sW p > r && ! grep -q " helper$" r && readelf -sW p > r && grep -q " main$" r'
check "--discard-all" 'link -Wl,--discard-all && readelf -sW p > r && ! grep -q " helper$" r'
check "--hash-style=none" 'link -Wl,--hash-style=none && readelf -SW p > r && ! grep -q "\.gnu\.hash\|\.hash " r'
check "--spare-program-headers" 'link -Wl,--spare-program-headers=3 && readelf -lW p > r && [ "$(grep -c "^  NULL" r)" -ge 3 ]'
check "--section-align" 'link -Wl,--section-align=.text=0x10000 && readelf -SW p > r && grep "\.text " r > r2 && grep -q " 65536$" r2'
check "--section-align, no power of two" '! link -Wl,--section-align=.text=3'
check "-z start-stop-visibility=hidden" 'link -Wl,-z,start-stop-visibility=hidden && readelf -sW p > r && grep "__start_mysec" r > r2 && grep -q HIDDEN r2'
check "-z start-stop-visibility=protected is refused" '! link -Wl,-z,start-stop-visibility=protected'
for opt in --mmap-output-file --no-mmap-output-file --ignore-data-address-equality --error-rwx-segments -z,execstack-if-needed -z,separate-loadable-segments; do
  check "$opt" "link -Wl,$opt"
done
printf 'void _start(void) { for (;;); }\n' > s.c
gcc -c -ffreestanding s.c -o s.o
if [ "$(uname -m)" = x86_64 ]; then
  check "-N links" 'gcc -B "$nfld" -nostdlib -static s.o -o s -Wl,-N'
  check "--error-rwx-segments with -N" '! gcc -B "$nfld" -nostdlib -static s.o -o s -Wl,-N,--error-rwx-segments 2> err && grep -q "writable and executable" err'
else # (AArch64: -N is left to another linker)
  check "-N is refused" '! gcc -B "$nfld" -nostdlib -static s.o -o s -Wl,-N 2> err && grep -q "x86-64 and riscv64 only" err'
fi
printf 'int f(void); int main(void) { return 0; } int (*p)(void) = f;\n' > u.c
gcc -c u.c -o u.o
check "--noinhibit-exec writes the output despite an undefined name" 'gcc -B "$nfld" u.o -o u -Wl,--noinhibit-exec && ./u'
# --gdb-index: the units, their addresses and the names that -ggnu-pubnames gives
cat > g.cc <<'C'
namespace ns { struct S { int m(int); }; int S::m(int x) { return x + 1; } int total = 5; }
int main() { ns::S s; return s.m(ns::total) - 6; }
C
for v in 4 5; do # (readelf 2.38 writes a unit's number as T0, 2.42 as 0)
  g++ -c -g -gdwarf-$v -ggnu-pubnames -ffunction-sections g.cc -o g.o || exit 1
  check "--gdb-index, DWARF $v" 'g++ -B "$nfld" g.o -o g -Wl,--gdb-index && ./g && readelf --debug-dump=gdb_index g > idx && grep -q "Version 7" idx && grep -qE " ns::S::m: T?0 \[global, function\]" idx && grep -qE " ns::total: T?0 " idx && [ "$(sed -n "/^Address table/,/^Symbol table/p" idx | grep -c "^0")" -ge 2 ]'
done
check "--gdb-index with compressed debug sections" 'g++ -B "$nfld" g.o -o gz -Wl,--gdb-index,--compress-debug-sections=zlib && ./gz && readelf --debug-dump=gdb_index gz > r && grep -q "ns::S::m" r'
check "--gdb-index goes to the separate debug file" 'g++ -B "$nfld" g.o -o gs -Wl,--gdb-index,--separate-debug-file && readelf -SW gs > r && ! grep -q gdb_index r && readelf -SW gs.dbg > r && grep -q gdb_index r'
check "--no-gdb-index" 'g++ -B "$nfld" g.o -o gn -Wl,--gdb-index,--no-gdb-index && readelf -SW gn > r && ! grep -q gdb_index r'
if command -v gdb > /dev/null; then
  check "gdb reads the index" 'gdb -batch -ex "mt print objfiles g" -ex "info line ns::S::m" g > gdb.out 2>&1; grep -q "gdb_index: version 7" gdb.out && grep -q "Line 1 of" gdb.out'
fi
g++ -c -g g.cc -o np.o || exit 1
check "--gdb-index without pubnames warns and writes no index" 'g++ -B "$nfld" np.o -o np -Wl,--gdb-index 2> err && ./np && grep -q "no .gdb_index" err && readelf -SW np > r && ! grep -q gdb_index r'
printf 'int other(int x) { return x; }\n' > m.c; gcc -c -g m.c -o m.o
check "--gdb-index with one unit lacking pubnames writes no index" 'g++ -B "$nfld" g.o m.o -o gm -Wl,--gdb-index 2> err && readelf -SW gm > r && ! grep -q gdb_index r && grep -q "without -ggnu-pubnames" err'
echo "nfld mold options: $passed passed, $failed failed"
[ "$failed" = 0 ]
