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
# String merging by several processes (over a megabyte of strings): strings that only later files have, shared ones, wide
# and aligned ones. The program reads each back, and the output is the one that a single process writes.
for i in 0 1 2 3 4 5; do
  {
    echo '#include <wchar.h>'
    echo "const char *get$i(int n) { switch (n) {"
    for n in $(seq 0 399); do
      printf 'case %d: return "file %d string %d %s";\n' "$n" "$i" "$n" "$(printf 'x%.0s' $(seq 1 $((500 + n % 7))))"
      printf 'case %d: return "shared string %d %s";\n' "$((n + 400))" "$((n + i))" "$(printf 'y%.0s' $(seq 1 300))"
    done
    echo 'default: return ""; } }'
    echo "const wchar_t *wide$i(int n) { return n ? L\"wide of file $i\" : L\"wide of all\"; }"
    echo "const char *aligned$i(int n) { static const char a[] __attribute__((aligned(8))) = \"x\"; return n ? a : \"padded string of every file, sixteen or more\"; }"
  } > m$i.c
done
{
  echo '#include <stdio.h>'
  echo '#include <string.h>'
  echo '#include <wchar.h>'
  for i in 0 1 2 3 4 5; do echo "const char *get$i(int); const wchar_t *wide$i(int); const char *aligned$i(int);"; done
  echo 'int main(void) { unsigned long sum = 0; int same = 0;'
  for i in 0 1 2 3 4 5; do
    echo "for (int n = 0; n < 800; n++) for (const char *p = get$i(n); *p; p++) sum = sum * 31 + (unsigned char)*p;"
    echo "sum += wcslen(wide$i(0)) + 3 * wcslen(wide$i(1)) + strlen(aligned$i(0)); same += get$i(401) == get0(401 + $i) && wide$i(0) == wide0(0);"
  done
  echo 'printf("%lu %d\n", sum, same); return 0; }'
} > mm.c
gcc -O1 -c m0.c m1.c m2.c m3.c m4.c m5.c mm.c && gcc m[0-5].o mm.o -o mref || exit 1
check "merged strings by several processes" 'gcc -B "$nfld" m[0-5].o mm.o -o mpar -Wl,--threads=4 && [ "$(./mpar)" = "$(./mref)" ]'
check "the same output by one process" 'gcc -B "$nfld" m[0-5].o mm.o -o mone -Wl,--threads=1 && cmp mpar mone'
check "equal strings of different files are one" './mpar > r && grep -q " 6$" r'
# The compiled linker merges a megabyte of strings or more with the table of scripts/nfld-codec.c, CRuby's with a Hash: the
# same bytes, of strings (the m files' are 1.4 MB), of wide strings and of constants, by threads, processes and one of them.
for i in 0 1; do
  {
    echo '.section .rodata.str4.4,"aMS",@progbits,4'
    for n in $(seq $((i * 9000)) $((i * 9000 + 17999))); do echo ".string32 \"wide string number $n\""; done
    echo '.section .rodata.cst8,"aM",@progbits,8'
    for n in $(seq $((i * 40000)) $((i * 40000 + 79999))); do echo ".quad $n"; done
  } > w$i.s
done
gcc -c w0.s w1.s || exit 1
repo=$here/../..
. "$repo/scripts/nfcxx-mrbbc-fresh.sh"
if nfcxx_mrbbc_fresh "$repo" "$repo/build/mrbbc-scripts/nfld"; then
  check "CRuby merges them" 'NFCXX_NFLD_BACKEND=ruby gcc -B "$nfld" m[0-5].o mm.o w0.o w1.o -o mruby && [ "$(./mruby)" = "$(./mref)" ]'
  check "the constants and wide strings of two files are there once" 'gcc -B "$nfld" mm.o m[0-5].o -o mwithout && d=$(($(stat -c%s mruby) - $(stat -c%s mwithout))) && [ "$d" -gt 3400000 ] && [ "$d" -lt 3900000 ]'
  check "the compiled linker's table: the same bytes" 'NFCXX_NFLD_BACKEND=mrbbc gcc -B "$nfld" m[0-5].o mm.o w0.o w1.o -o mnat && cmp mruby mnat'
  check "the same by one thread" 'NFCXX_NFLD_BACKEND=mrbbc gcc -B "$nfld" m[0-5].o mm.o w0.o w1.o -o mnat1 -Wl,--threads=1 && cmp mruby mnat1'
  check "the same by processes" 'PARALLEL_MAP_FORK=1 NFCXX_NFLD_BACKEND=mrbbc gcc -B "$nfld" m[0-5].o mm.o w0.o w1.o -o mnatf && cmp mruby mnatf'
  check "the same with no mapped output" 'NFCXX_NFLD_BACKEND=mrbbc gcc -B "$nfld" m[0-5].o mm.o w0.o w1.o -o mnatm -Wl,--no-mmap-output-file && cmp mruby mnatm'
elif [ -n "${NFLD_REQUIRE_NATIVE:-}" ]; then
  failed=$((failed + 1)); echo "FAIL no fresh native build (bundle exec ruby scripts/setup-mrbbc-scripts.rb --script=nfld)"
fi
# Debug information about a function that went with its group (an inline function that two files have): its address is 0,
# as the two units' own are (GNU ld gives it the address of the copy that stayed), and the units' range lists end where
# GNU ld's do.
printf 'inline int twice(int x) { return 2 * x; }\nint one(int x) { return twice(x) + 1; }\n' > d1.cc
printf 'inline int twice(int x) { return 2 * x; }\nint one(int);\nint main(int c, char **) { return twice(c) + one(c) == 5 ? 0 : 1; }\n' > d2.cc
g++ -g -O0 -c d1.cc d2.cc && g++ d1.o d2.o -o dref || exit 1
low_pcs() { readelf --debug-dump=info "$1" 2> /dev/null | grep -c "DW_AT_low_pc *: 0\(x0\)*$"; }
check "a dropped function has address 0 in the debug information" 'g++ -B "$nfld" d1.o d2.o -o dnew && ./dnew && [ "$(low_pcs dnew)" = 3 ]'
check "the same by one process" 'g++ -B "$nfld" d1.o d2.o -o done1 -Wl,--threads=1 && cmp dnew done1'
check "its range lists end as with GNU ld" 'readelf --debug-dump=Ranges dnew > r1 2> /dev/null; readelf --debug-dump=Ranges dref > r2 2> /dev/null; [ "$(grep -c "<End of list>" r1)" = "$(grep -c "<End of list>" r2)" ]'
echo "nfld mold options: $passed passed, $failed failed"
[ "$failed" = 0 ]
