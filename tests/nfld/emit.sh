#!/usr/bin/env bash
# --emit-relocs, -n, -N and --oformat=binary (scripts/nfld-emit.rb, docs/notes/nfld.md), against GNU ld.
# bash tests/nfld/emit.sh (run.sh runs it)
set -u
here=$(cd "$(dirname "$0")" && pwd -P); repo=$(cd "$here/../.." && pwd -P)
case "$(uname -sm)" in "Linux x86_64") ;; *) echo "nfld emit-relocs, -n, -N, binary: skipped (x86-64 only)"; exit 0 ;; esac
. "$here/lib.sh"
q=-Wl,--emit-relocs
mine=(ruby "$repo/scripts/nfld.rb")

cat > a.c <<'EOF'
#include <stdio.h>
__thread int t = 3; int g = 7; static int s = 2; const char *msg = "hi there";
extern int other(int); extern __thread int ot;
int table[3] = {1, 2, 3}; int *at = &table[2];
static void __attribute__((noinline)) f(void) { printf("%s %d %d %d %d %s\n", msg, g + s, t + ot, other(4), *at, "there"); }
int unused(void) { return other(1); }
int main(void) { f(); return 0; }
EOF
echo '__thread int ot = 5; static int k = 9; int other(int x) { return x * k + ot + sizeof "hi there"; }' > b.c
gcc -O1 -g -fPIC -ffunction-sections -c a.c b.c || bad "compile"
for mode in -static -no-pie -pie -static-pie "-no-pie -Wl,--gc-sections" "-static -Wl,--gc-sections"; do
  # shellcheck disable=SC2086
  same "-q" gcc $mode $q a.o b.o
  says "-q $mode: the relocations say what the bytes are" "ok" ruby "$here/relocs.rb" new
done
gcc "${nfld[@]}" -no-pie -Wl,--icf=all $q -o new a.o b.o || bad "-q --icf: link"
says "-q --icf: the relocations" "ok" ruby "$here/relocs.rb" new
says "-q: the sections of GNU ld's" "" sh -c '
  gcc -pie -Wl,-q -o ref a.o b.o && gcc -B "'"$repo"'/scripts/nfld-bin" -pie -Wl,-q -o new a.o b.o
  for f in ref new; do readelf -SW $f | grep -o " \.rela\.\(text\|data\|eh_frame\|debug_info\|debug_line\) " | sort > $f.names; done
  cmp -s ref.names new.names || diff ref.names new.names'
# the relocations of the functions of a.o and b.o: the same types against the same names as GNU ld has (in a -pie, where
# both make a load through the GOT a lea)
rels() { readelf -rW "$1" | awk '/^Relocation section/ { on = /rela\.text/ } on && $5 ~ /^(f|main|g|msg|at|table|other|t|ot)$/ { print $3, $5, $6, $7 }' | sort; }
if [ "$(rels ref)" = "$(rels new)" ] && [ -n "$(rels new)" ]; then ok; else bad "-q: other relocations than GNU ld's"; diff <(rels ref) <(rels new) | head; fi
same "-q, compressed debug sections" gcc -static $q -Wl,--compress-debug-sections=zlib a.o b.o
says "-q compressed: the relocations" "ok" ruby "$here/relocs.rb" new
says "-q compressed: binutils reads it" "" sh -c 'readelf -rW --debug-dump=info new 2>&1 > /dev/null | head -3'
g++ "${nfld[@]}" -static $q -o new -x c++ - <<< '#include <iostream>
int main() { try { throw 1; } catch (int i) { std::cout << i << "\n"; } }' || bad "-q: C++"
says "-q: C++ runs" "1" ./new
says "-q: C++'s relocations" "ok" ruby "$here/relocs.rb" new
printf 'SECTIONS { . = 0x400000 + SIZEOF_HEADERS; .text : { *(.text*) } . = ALIGN(0x1000); .data : { *(.data*) *(.got*) } .bss : { *(.bss*) *(COMMON) } }\n' > q.ld
echo 'int v = 4; int *p = &v; static long sys(long n, long a) { long r; __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a) : "rcx", "r11", "memory"); return r; }
void _start(void) { sys(60, *p); }' > s.c
gcc -O1 -ffreestanding -fno-pic -fno-asynchronous-unwind-tables -c s.c
"${mine[@]}" -T q.ld -q -o new s.o || bad "-q with a script: link"
./new; [ $? = 4 ] && ok || bad "-q with a script: it runs"
says "-q with a script: the relocations" "ok" ruby "$here/relocs.rb" new
leaves "x86-64 only" -m aarch64linux -q s.o
refuses "--emit-relocs with --strip-all" -q -s s.o

# -n and -N: one segment for everything, and the headers are not loaded
cat > n.c <<'EOF'
static long sys(long n, long a, long b, long c) { long r; __asm__ volatile("syscall" : "=a"(r) : "a"(n), "D"(a), "S"(b), "d"(c) : "rcx", "r11", "memory"); return r; }
char buf[10000]; int d = 42; const char ro[] = "ok\n";
void _start(void) { d++; buf[9999] = d; sys(1, 1, (long)ro, 3); sys(60, buf[9999] == 43 ? 0 : 1, 0, 0); }
EOF
gcc -O1 -ffreestanding -fno-pic -fno-stack-protector -fno-asynchronous-unwind-tables -fcf-protection=none -c n.c || bad "compile n.c"
loads() { readelf -lW "$1" 2> /dev/null | awk '$1 == "LOAD" { print $7 $8 $9 }' | sed 's/0x[0-9a-f]*$//' | tr '\n' ' '; }
for f in -n -N --nmagic --omagic; do
  "${mine[@]}" $f -o new n.o || { bad "$f: link"; continue; }
  says "$f: it runs" "ok" ./new
  says "$f: one segment, as GNU ld" "RWE " loads new
  says "$f: the headers are not loaded" "" sh -c "readelf -lW new | awk '\$1 == \"LOAD\" && \$2 == \"0x000000\"'"
done
text_flags() { readelf -SW "$1" | grep -o ' \.text .*' | awk '{ print $7 }'; }
"${mine[@]}" -N -o new n.o; says "-N: the code is writable" "WAX" text_flags new
"${mine[@]}" -n -o new n.o; says "-n: the code is not" "AX" text_flags new
"${mine[@]}" -N --no-omagic -o new n.o; says "--no-omagic: the headers are loaded" "0x000000" sh -c "readelf -lW new | awk '\$1 == \"LOAD\" { print \$2; exit }'"
# a boot block: the code where the machine starts it, before what GNU ld puts first
"${mine[@]}" -N -e _start -Ttext 0x7c00 -o new n.o || bad "-N -Ttext: link"
ld -N -e _start -Ttext 0x7c00 -o ref n.o 2> /dev/null
for f in ref new; do objcopy -O binary -j .text $f $f.text; done
if [ "$(stat -c%s ref.text)" = "$(stat -c%s new.text)" ]; then ok; else bad "-N -Ttext: .text is $(stat -c%s new.text) bytes, not $(stat -c%s ref.text)"; fi
says "-N -Ttext: where .text is" "0000000000007c00" sh -c "readelf -SW new | grep -o ' \.text .*' | awk '{ print \$3 }'"
says "-N -Ttext: the segments are in order" "" sh -c "readelf -lW new | awk '\$1 == \"LOAD\" { print \$3 }' > at; sort at | cmp -s - at || cat at"
echo 'SECTIONS { . = 0x400000; .text : { *(.text*) } .rodata : { *(.rodata*) } .data : { *(.data*) } .bss : { *(.bss*) *(COMMON) } }' > n.ld
"${mine[@]}" -n -T n.ld -o new n.o || bad "-n with a script: link"
says "-n with a script: the headers are not loaded" "" sh -c "readelf -lW new | awk '\$1 == \"LOAD\" && \$2 == \"0x000000\"'"
refuses "undefined symbol __ehdr_start" -N n.o "$(gcc -print-file-name=libc.a)" -u _dl_relocate_static_pie
leaves "with -shared or -pie" -N -shared n.o
leaves "with -shared or -pie" -n -pie n.o

# --oformat=binary, against GNU ld's own
cat > b.ld <<'EOF'
SECTIONS { . = 0x100000; .text : { *(.text*) } .rodata : { *(.rodata*) } .data 0x200000 : AT(0x101000) { *(.data*) }
  .bss : { *(.bss*) *(COMMON) } /DISCARD/ : { *(.note*) *(.comment) *(.eh_frame) } }
EOF
ld --oformat=binary -T b.ld -o ref n.o || bad "GNU ld: binary"
for f in --oformat=binary "--oformat binary"; do
  # shellcheck disable=SC2086
  "${mine[@]}" $f -T b.ld -o new n.o || bad "$f: link"
  if cmp -s ref new; then ok; else bad "$f: $(stat -c%s new) bytes, not GNU ld's $(stat -c%s ref)"; fi
done
"${mine[@]}" -o new.elf n.o && "${mine[@]}" --oformat=binary -o new n.o && objcopy -O binary new.elf ref || bad "binary without a script"
if cmp -s ref new; then ok; else bad "binary without a script: not objcopy's"; fi
"${mine[@]}" --oformat=elf64-x86-64 -o new n.o; says "--oformat=elf64-x86-64" "ok" ./new
leaves "--oformat=srec" --oformat=srec n.o
leaves "-r with --emit-relocs" -r --oformat=binary n.o

# the native build writes what Ruby does
same_bytes -static $q a.o b.o
same_bytes -nostdlib -static -Wl,-N n.o
same_bytes -nostdlib -static -Wl,--oformat=binary n.o
printf 'main\n' > keep.txt; echo 'int main(void) { return 0; }' > kept.c; gcc -c kept.c
leaves "--retain-symbols-file" --emit-relocs --retain-symbols-file=keep.txt kept.o

echo "nfld emit-relocs, -n, -N, binary: $pass passed, $fail failed"
[ "$fail" = 0 ]
