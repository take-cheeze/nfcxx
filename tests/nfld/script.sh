#!/usr/bin/env bash
# nfld's linker scripts (scripts/nfld-script.rb, docs/notes/nfld.md): each is given to GNU ld too, and the two outputs have the
# same sections, addresses, load addresses, names and bytes, or run the same.   bash tests/nfld/script.sh (run.sh runs it)
# shellcheck disable=SC2016
set -u
here=$(cd "$(dirname "$0")" && pwd -P); repo=$(cd "$here/../.." && pwd -P)
[ "$(uname -sm)" = "Linux x86_64" ] || { echo "nfld: skipped (Linux x86-64 only)"; exit 0; }
. "$here/lib.sh"

# What two outputs have to have in common: the sections with their addresses, the loaded parts' load addresses, and the names
shape() {
  objdump -h "$1" | awk '/^ +[0-9]+ /{print $2, $3, $4, $5}' | sed "s/^\(\.debug_[a-z_]*\|\.comment\) .*/\1/"
  nm "$1" | awk '{print $3, $1}' | sort
}
# alike NAME SECTIONS ARGS...: linked by both; SECTIONS have the same bytes
alike() {
  local name=$1 parts=$2 s; shift 2
  ld --no-warn-rwx-segments -o ref "$@" 2> err || ld -o ref "$@" 2> err || { bad "$name: GNU ld"; cat err; return; }
  ruby "$repo/scripts/nfld.rb" -o new "$@" 2> err || { bad "$name: nfld"; head -5 err; return; }
  shape ref > ref.shape; shape new > new.shape
  if cmp -s ref.shape new.shape; then ok; else bad "$name: laid out in another way"; diff ref.shape new.shape | head -${NFLD_DIFF:-10}; fi
  for s in $parts; do
    objcopy -O binary -j "$s" ref ref.bin; objcopy -O binary -j "$s" new new.bin
    if cmp -s ref.bin new.bin; then ok; else bad "$name: the bytes of $s"; fi
  done
  native_too "$@"
}
native_too() {
  [ -n "$native" ] || { [ -z "${NFLD_REQUIRE_NATIVE:-}" ] || bad "no fresh native build"; return; }
  mv new new.ruby; "$repo/build/mrbbc-scripts/nfld" -o new "$@" 2> err; ruby "$repo/scripts/nfld.rb" -o new.ruby "$@" 2> err2
  if cmp -s new new.ruby && cmp -s err err2; then ok; else bad "the native build writes other bytes ($*)"; fi
}
plain="-O1 -fno-pic -fcf-protection=none -fno-asynchronous-unwind-tables -fno-stack-protector -mcmodel=small"

# ---- GNU ld's own scripts, for whole programs
default() { ld --verbose "$@" | sed '/^=====/,/^=====/!d;/^=====/d'; }
default > default.ld; default -pie > pie.ld; default -shared > shared.ld; default -pie -z now > now.ld
for f in main other; do g++ -O2 -g -fPIC -ffunction-sections -c -o $f.o "$here/$f.cpp" || bad "compile $f.cpp"; done
same "ld's script" g++ -static main.o other.o -Wl,-T,default.ld
same "ld's script" g++ -no-pie main.o other.o -Wl,-T,default.ld
same "ld's script, --gc-sections" g++ -no-pie main.o other.o -Wl,-T,default.ld -Wl,--gc-sections
same "ld's script" g++ -pie main.o other.o -Wl,-T,pie.ld
same "ld's script, -z now" g++ -pie main.o other.o -Wl,-T,now.ld -Wl,-z,now
says "a RELRO part, no page to write and run" "1 0" sh -c 'echo $(readelf -lW new | grep -c GNU_RELRO) $(readelf -lW new | grep -c "LOAD.*RWE")'
says "readelf's warnings" "" sh -c 'readelf -aW new 2>&1 > /dev/null'
g++ -O2 -fPIC -c -o shlib.o "$here/shlib.cpp"; g++ -O2 -fPIC -c -o shmain.o "$here/shmain.cpp"
g++ -shared -o libsh.so shlib.o && g++ -o prog shmain.o -L. -lsh -Wl,-rpath,'$ORIGIN' && ./prog > want
g++ "${nfld[@]}" -shared -o libsh.so shlib.o -Wl,-T,shared.ld || bad "a library with ld's script"
says "a library with ld's script" "$(cat want)" ./prog
same_bytes main.o other.o -static -Wl,-T,default.ld
same_bytes main.o other.o -pie -Wl,-T,pie.ld

# ---- INSERT: more in the default layout
cat > insert.c <<'E'
#include <stdio.h>
__attribute__((section(".mine"))) int a = 1, b = 2;
extern int mine_start[], mine_end[];
extern char _end[], __bss_start[];
static int zero[100];
int main(void) { printf("%d %d %d\n", (int)(mine_end - mine_start), mine_start[1], (char *)zero >= __bss_start && (char *)zero < _end); return 0; }
E
echo 'SECTIONS { .mine : { mine_start = .; KEEP(*(.mine)) mine_end = .; } } INSERT AFTER .data;' > after.ld
echo 'SECTIONS { .mine : { mine_start = .; KEEP(*(.mine)) mine_end = .; } } INSERT BEFORE .data;' > before.ld
gcc -O1 -fPIC -c insert.c
for s in after before; do
  for mode in -static -no-pie -pie "-pie -Wl,--gc-sections"; do
    # shellcheck disable=SC2086
    same "INSERT $s" gcc $mode insert.o -Wl,-T,$s.ld
  done
  says "INSERT $s: its place" yes sh -c "readelf -SW new | grep -o ' \.mine \| \.data ' | tr -d ' \n' | grep -q '^$([ $s = after ] && echo '\.data\.mine' || echo '\.mine\.data')\$' && echo yes"
done
leaves "commands beside those of an INSERT" -T after.ld -T default.ld insert.o
echo 'SECTIONS { .x : { *(.x) } } INSERT AFTER .nowhere;' > nowhere.ld; refuses "INSERT: there is no section .nowhere" -T nowhere.ld insert.o

# ---- a microcontroller's: MEMORY, AT>, NOLOAD, fills, data and names
cat > mcu.c <<'E'
int data1 = 0x11, data2 __attribute__((aligned(16))) = 0x22, bss1[10], common1;
const char ro[] = "hello";
static int (*fp)(void);
__attribute__((section(".isr_vector"))) void *const vectors[] = {(void *)0x2000, (void *)1};
__attribute__((constructor)) static void c1(void) { bss1[1]++; }
__attribute__((constructor(200))) static void c2(void) { bss1[2]++; }
__attribute__((constructor(150))) static void c3(void) { bss1[2]++; }
__attribute__((section(".noinit"))) int kept_in_ram[4];
__attribute__((section(".ramfunc"))) int in_ram(void) { return data1; }
int unused(void) { return 9; }
extern int _sidata, _sdata, _edata;
void reset(void) {
  int *s = &_sidata, *d = &_sdata;
  while (d < &_edata) *d++ = *s++;
  fp = in_ram;
  bss1[0] = fp() + data2 + ro[0] + kept_in_ram[0] + common1;
  for (;;) {}
}
E
cat > mcu.ld <<'E'
/* flash and ram */
MEMORY
{
  FLASH (rx) : ORIGIN = 0x08000000, LENGTH = 512K
  RAM (rwx)  : org = 0x20000000, l = 192K
}
REGION_ALIAS("REGION_TEXT", FLASH)
ENTRY(reset)
_estack = ORIGIN(RAM) + LENGTH(RAM);
STACK = DEFINED(STACK) ? STACK : 24K;
heap_limit = _estack - STACK;
SECTIONS
{
  .text : { KEEP(*(.isr_vector)) *(.text .text.*) . = ALIGN(16); *(.rodata .rodata.*) KEEP(*(.init)) . = ALIGN(4); } > REGION_TEXT =0xff
  .init_array :
  {
    PROVIDE_HIDDEN(__init_array_start = .);
    KEEP(*(SORT(.init_array.*)))
    KEEP(*(.init_array*))
    PROVIDE_HIDDEN(__init_array_end = .);
  } > FLASH
  _sidata = LOADADDR(.data);
  .data : { . = ALIGN(8); _sdata = .; *(.data .data.*) *(.ramfunc) . = ALIGN(8); _edata = .; } > RAM AT > FLASH
  .bss (NOLOAD) : { . = ALIGN(8); _sbss = .; *(.bss .bss.*) *(COMMON) . = ALIGN(8); _ebss = .; } > RAM
  .noinit (NOLOAD) : { *(.noinit*) } > RAM
  .stack (NOLOAD) : { . = ALIGN(16); . += 0x400; _stack_top = .; } > RAM
  .info : { BYTE(1) SHORT(0x0302) LONG(_edata - _sdata) QUAD(_sidata) FILL(0xabcd) . = ALIGN(32); } > FLASH
  . = ALIGN(8);
  end = .;
  PROVIDE(_end = .);
  PROVIDE(in_ram = 5);
  ASSERT(end <= heap_limit, "too much data")
  /DISCARD/ : { *(.comment) *(.eh_frame) *(.note*) }
}
E
# shellcheck disable=SC2086
gcc $plain -fcommon -ffunction-sections -c mcu.c || bad "compile mcu.c"
alike "MEMORY" ".text .init_array .data .info" -T mcu.ld mcu.o
alike "MEMORY, --gc-sections and --defsym" ".text .data .info" -T mcu.ld --gc-sections --defsym STACK=0x1000 mcu.o
says "--gc-sections with a script" "" sh -c 'nm new | grep unused'
sed 's/192K/1K/' mcu.ld > small.ld; refuses "section .stack does not fit in region RAM: it is 96 bytes too small" -T small.ld mcu.o
sed 's/end <= heap_limit/end > heap_limit \&\& end == 0/' mcu.ld > assert.ld; refuses "too much data" -T assert.ld mcu.o

# ---- a kernel's: PHDRS, load addresses apart from the others, and -2 GiB
cat > kernel.c <<'E'
extern char kernel_end[], text_start[];
int data = 3, zero[5000];
const char *text = "hi";
int kernel_main(void) { return data + zero[1] + text[0] + (kernel_end - text_start); }
__attribute__((section(".boot.text"))) void _start(void) { __asm__("mov $kernel_end-0xffffffff80000000, %eax"); kernel_main(); }
E
# shellcheck disable=SC2086
gcc $plain -mcmodel=kernel -c kernel.c || bad "compile kernel.c"
cat > kernel.ld <<'E'
OUTPUT_FORMAT(elf64-x86-64) OUTPUT_ARCH(i386:x86-64) ENTRY(_start)
BASE = 0xffffffff80000000;
PHDRS { boot PT_LOAD FLAGS(5); text PT_LOAD FLAGS((1 << 0) | (1 << 2)); data PT_LOAD FLAGS(6); stack PT_GNU_STACK FLAGS(6); }
SECTIONS
{
  . = 1M;
  .boot : { *(.boot.data) *(.boot.text) } :boot
  . += BASE;
  text_start = .;
  .text ALIGN(4K) : AT(ADDR(.text) - BASE) { *(.text*) } :text
  .rodata ALIGN(4K) : AT(ADDR(.rodata) - BASE) { *(.rodata*) }
  .data BLOCK(4K) : AT(ADDR(.data) - BASE) { *(.data*) } :data
  .bss : AT(ADDR(.bss) - BASE) { *(.bss*) *(COMMON) }
  . = ALIGN(4096);
  kernel_end = .;
  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
E
alike "PHDRS and a high half" ".boot .text .rodata .data" -z max-page-size=4096 -T kernel.ld kernel.o
says "PHDRS: the segments" "$(readelf -lW ref | awk '/^  (LOAD|GNU_STACK)/{print $1, $3, $4, $5, $6, $7, $8}')" sh -c \
  "readelf -lW new | awk '/^  (LOAD|GNU_STACK)/{print \$1, \$3, \$4, \$5, \$6, \$7, \$8}'"

# ---- a vDSO's: a library in one segment, whose tables the script places, with its VERSION
cat > vdso.ld <<'E'
SECTIONS
{
  . = SIZEOF_HEADERS;
  .hash : { *(.hash) } :text
  .gnu.hash : { *(.gnu.hash) }
  .dynsym : { *(.dynsym) } .dynstr : { *(.dynstr) }
  .gnu.version : { *(.gnu.version) } .gnu.version_d : { *(.gnu.version_d) } .gnu.version_r : { *(.gnu.version_r) }
  .dynamic : { *(.dynamic) } :text :dynamic
  .rodata : { *(.rodata*) *(.got) *(.data*) *(.bss*) } :text
  .eh_frame_hdr : { *(.eh_frame_hdr) } :text :eh_frame_hdr
  .eh_frame : { KEEP(*(.eh_frame)) } :text
  . = ALIGN(16);
  .text : { *(.text*) } :text =0x90909090
  /DISCARD/ : { *(.comment) *(.note*) }
}
PHDRS { text PT_LOAD FLAGS(5) FILEHDR PHDRS; dynamic PT_DYNAMIC FLAGS(4); eh_frame_hdr 0x6474e550; }
VERSION { LINUX_2.6 { global: vdso_time; local: *; }; }
E
echo 'int vdso_time(void) { return 4; } int vdso_private(void) { return 5; }' > vdso.c; gcc -O1 -fPIC -fcf-protection=none -c vdso.c
gcc "${nfld[@]}" -shared -nostdlib -Wl,-T,vdso.ld -Wl,--hash-style=both -Wl,--build-id -o vdso.so vdso.o || bad "vdso: the link"
cat > load.c <<'E'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>
int main(void) {
  void *h = dlopen("./vdso.so", RTLD_NOW);
  if (!h) { puts(dlerror()); return 1; }
  printf("%d %d\n", ((int (*)(void))dlvsym(h, "vdso_time", "LINUX_2.6"))(), dlsym(h, "vdso_private") == 0);
  return 0;
}
E
gcc -o load load.c -ldl; says "vdso" "4 1" ./load
says "vdso: its segments" "LOAD DYNAMIC GNU_EH_FRAME " sh -c "readelf -lW vdso.so | awk '/^  [A-Z_]+ +0x/{printf \"%s \", \$1}'"

# ---- load addresses
cat > six.s <<'E'
.globl _start
.text
_start: ret
.section .a, "aw"; .quad 1
.section .b, "aw"; .quad 2
.section .c, "aw"; .quad 3
.section .d, "aw"; .quad 4
.section .e, "aw"; .quad 5
.section .f, "aw"; .quad 6
E
as -o six.o six.s
cat > lma1.ld <<'E'
MEMORY { F : ORIGIN = 0x1000, LENGTH = 64K  R (w) : ORIGIN = 0x100000, LENGTH = 64K }
SECTIONS
{
  .text : { *(.text) } >F
  .a : { *(.a) } >R AT>F
  .b : { *(.b) } >R
  .c 0x100100 : { *(.c) } >R
  .d : AT(0x5000) { *(.d) } >R
  .e : { *(.e) } >R
  .f 0x100400 : { *(.f) }
}
E
cat > lma2.ld <<'E'
SECTIONS
{
  .text 0x400000 : AT(0x2000) { *(.text) }
  .a . : { *(.a) }
  .b 0x401000 : { *(.b) }
  .c : { *(.c) }
  .d ALIGN(16) : AT(0x9000) { *(.d) }
  .e : { *(.e) }
  . = 0x500000;
  .f : { *(.f) }
}
E
alike "AT> and what follows it" ".a .f" -T lma1.ld six.o
alike "AT() and what follows it" ".a .f" -T lma2.ld six.o

# ---- expressions: what is relative to a section, in one and outside
cat > values.ld <<'E'
SECTIONS
{
  . = 0x400000;
  .text :
  {
    *(.text) . += 16; q = .; a1 = q - 0x400000; a2 = (q - 0x400000) < 100; a3 = q / 2; a4 = ALIGN(q, 0x1000); a5 = q & 0xfff;
    a6 = (q - 8) - (q - 9); a7 = 7; a8 = a7 + 1; a9 = SIZEOF(.a) + ALIGNOF(.b); LONG(q) QUAD(later) SHORT(-2)
  }
  .a 0x500100 : { *(.a) w = .; b1 = q + 1; b2 = w - q; b3 = MAX(w, q); b4 = ABSOLUTE(q); b5 = ADDR(.text) + 4; . = . + 3; b6 = .; }
  c1 = q - 0x400000; c2 = (q - 0x400000) < 100; c3 = q / 2; c4 = ALIGN(q, 0x1000); c5 = q & 0xfff; c6 = -q; c7 = ~q;
  c8 = q == 0x400011; c9 = (q ? 1 : 2); d1 = !q; d2 = q * 2; d3 = q << 1; d4 = (q + 1) * 2; d5 = w - q; d6 = q < w; d7 = 0x400011 == q;
  d8 = 1 + q; d9 = a7; e1 = a7 + 1; e2 = ADDR(.a) & 0xfff; e3 = q % 7; e4 = q | 1; e5 = MIN(q, 5); e6 = ALIGN(q, 4) + 1;
  e7 = 2 + 3 * 4 - 6 / 2 % 5; e8 = 1 || 0 && 0; e9 = 1 | 6 & 3; f1 = 0x10K + 010 + 3M; f2 = LOG2CEIL(q); f3 = DEFINED(q) + DEFINED(nothing) * 2;
  f4 = 5; f4 += 3; f4 <<= 4; f4 |= 1; f5 = (-8) / 3; f6 = -1 > 0; f7 = CONSTANT(COMMONPAGESIZE); f8 = later - 1; f9 = 7 - 3 - 2;
  .b ALIGN(64) + 8 : SUBALIGN(32) { *(.b) *(.c) }
  "g1" = . ; HIDDEN(g2 = .); PROVIDE(_start = 1); PROVIDE(unused_name = 2);
  later = SIZEOF(.b) + 100; . += 5; .d : ALIGN(256) { *(.d) } .e NEXT(0x1000) : { *(.e) }
  ASSERT(. > 0, "no") .f BLOCK(32) : { *(.f) }
}
E
alike "expressions" ".text .b" -T values.ld six.o
# (GNU ld 2.38 has no ^)
echo 'SECTIONS { .text : { *(.text) } ASSERT((1 | 6 ^ 3 & 2) == 5, "not 5") }' > xor.ld
ruby "$repo/scripts/nfld.rb" -o new -T xor.ld six.o && ok || bad "the operator ^"

# ---- which section goes where: patterns, files, SORT, EXCLUDE_FILE, and sections that no pattern takes
cat > parts.s <<'E'
.macro part name, value, align=1
.section \name, "aw"
.balign \align
.byte \value
.endm
.ifdef MAIN
.globl _start
_start:
.endif
part .t.b, 1+WHO
part .t.a, 2+WHO, 8
part .t.c, 3+WHO, 4
part .u.10, 4+WHO
part .u.9, 5+WHO
part .u, 6+WHO
part .init_array.00200, 7+WHO
part .init_array.101, 8+WHO
part .init_array, 9+WHO
part .v1, 10+WHO
part .v2, 11+WHO
part .w-x, 12+WHO
part .data, 13+WHO
part .lost.data, 14+WHO
.section .lost.text, "ax"; .byte 15+WHO
.section .lost.rodata, "a"; .byte 16+WHO
.section .lost.bss, "aw", @nobits; .zero 5
.section names, "aw"; .byte 17+WHO
.section .text; .byte 18+WHO
.section .bss; .zero 3
E
as --defsym WHO=0x00 --defsym MAIN=1 -o one.o parts.s; as --defsym WHO=0x20 -o two.o parts.s; as --defsym WHO=0x40 -o three.o parts.s
rm -f libthree.a; ar rcs libthree.a three.o
cat > parts.ld <<'E'
SECTIONS
{
  . = 0x10000;
  .text : { *(.text .text.*) }
  .rodata : { *(.rodata) }
  .t1 : { *two.o(.t.c) *(SORT(.t.*)) }
  .t2 : { *(SORT_BY_ALIGNMENT(.v*)) }
  .u : { *(EXCLUDE_FILE(*one.o) .u .u.9) *(SORT_BY_NAME(.u.*)) *libthree.a:(.w-x) EXCLUDE_FILE(two.o) *(.w-x) }
  .init_array : { KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*))) KEEP(*(.init_array)) }
  after_init = .;
  . = ALIGN(256);
  .data : { INCLUDE data.inc *(.u) }
  data_end = .;
  .bss : { *(.bss) }
  .none : { *(.nothing) none = .; }
  .forced : { . = .; }
  .zero : { . = ALIGN(. != 0 ? 32 : 1); }
  end = .;
}
E
echo '*(.data) . = ALIGN(16);' > data.inc
alike "patterns and orphans" ".text .t1 .t2 .u .init_array .data .w-x .lost.data .lost.text .lost.rodata names" -T parts.ld one.o two.o --whole-archive libthree.a
cat > align.ld <<'E'
SECTIONS { . = 0x10000; .t : { *(SORT_BY_ALIGNMENT(SORT_BY_NAME(.t.*))) *(SORT(SORT_BY_ALIGNMENT(.u*))) *(SORT_NONE(.v1)) SORT(*)(.v2) } /DISCARD/ : { *(.lost.*) } }
E
alike "SORT in SORT" ".t" -T align.ld two.o one.o
says "/DISCARD/" "" sh -c 'readelf -SW new | grep lost'
cat > boundaries.c <<'E'
extern const char __start_names[], __stop_names[];
const char name[] __attribute__((section("names"))) = "abcd";
long _start(void) { return __stop_names - __start_names; }
E
# shellcheck disable=SC2086
gcc $plain -c boundaries.c; echo 'SECTIONS { . = 0x20000; .text : { *(.text*) } }' > small.ld; alike "__start_ of an orphan" ".text names" -T small.ld boundaries.o

# ---- with other options
alike "--section-start" ".text .a" -T lma2.ld --section-start=.b=0x410000 --defsym=x=4 six.o
echo 'SECTIONS { . = SEGMENT_START("text-segment", 0x30000) + SIZEOF_HEADERS; .text : { *(.text) } .data : { *(.a .b .c .d .e .f) } }' > start.ld
alike "SEGMENT_START" ".text .data" -T start.ld six.o
alike "-Ttext-segment" ".text .data" -T start.ld -Ttext-segment=0x700000 six.o
mkdir -p dir; ar rcs dir/libd.a mcu.o
echo 'SEARCH_DIR(dir) INPUT(-ld) EXTERN(unused) SECTIONS { . = 0x10000; .text : { *(.text*) *(.rodata*) } .data : { *(.data*) *(.a) *(.isr_vector) } _sidata = .; _sdata = .; _edata = .; }' > input.ld
alike "SEARCH_DIR, INPUT and EXTERN" ".text .data" -T input.ld six.o

cat > defsym.ld <<'E'
A = DEFINED(A) ? A : 5; B = A; C = C1; PROVIDE(D = 7); E = D; SECTIONS { . = 0x1000; .text : { *(.text) } }
E
alike "--defsym after -T" ".text" -T defsym.ld --defsym A=1 --defsym C1=3 --defsym D=9 six.o
alike "--defsym before -T" ".text" --defsym A=1 --defsym C1=3 --defsym D=9 -T defsym.ld six.o
cat > gap.s <<'E'
.section .a1,"ax"; .globl _start; _start: .byte 1
.section .a2,"ax"; .balign 32; .byte 2
.section .a3,"aw"; .byte 3
.section .a4,"aw"; .balign 16; .byte 3
E
as gap.s -o gap.o
echo 'SECTIONS { . = 4096; .t : { *(.a1) . = ALIGN(4); *(.a2) . += 3; *(.a3) *(.a4) . += 40; } .u : { BYTE(1) . += 7; BYTE(2) } }' > gap.ld
alike "gaps in code" ".t .u" -T gap.ld gap.o

# an IFUNC whose PLT slot the program itself fills in (cosmopolitan's start does)
cat > slot.c <<'E'
#include <stdio.h>
static int one(void) { return 1; }
static int two(void) { return 2; }
static int (*pick(void))(void) { return one; }
int chosen(void) __attribute__((ifunc("pick")));
int main(void) {
  printf("%d ", chosen());
  __asm__ volatile("mov %0, chosen@GOTPCREL(%%rip)" : : "a"(two));
  printf("%d\n", chosen());
  return 0;
}
E
same "an IFUNC's slot written" gcc -static -O1 -fno-pic -Wl,-z,norelro slot.c

# ---- the errors, with their line, and what is left to another linker
script() { printf '%b' "$1" > t.ld; shift; "$1" "$2" -T t.ld six.o; }
script 'SECTIONS {\n .text : { *(.text) }\n .a : { *(.a) . = 0x1; }\n}' refuses "section .a: . cannot go back from 0x9 to 0x2"
script 'SECTIONS { .text : { *(.text) } x = nothing + 1; }' refuses "undefined symbol nothing, used in the linker script"
script 'SECTIONS { x = 1 / 0; }' refuses "a division by 0"
script 'SECTIONS { x = ADDR(.nothing); }' refuses "no section .nothing"
script 'SECTIONS {\n\n .text : { *(.text) \n' refuses "t.ld:4: a } is missing"
script 'SECTIONS {\n x = ;\n}' refuses 't.ld:2: ";" in an expression'
script 'SECTIONS { .text : { *(.text) } > ROM }' refuses "no memory region ROM"
script 'MEMORY { A (r) : ORIGIN = 0, LENGTH = 1K }\nSECTIONS { .text : { *(.text) } > A }' refuses "no memory region for section .a"
script 'SECTIONS { .text 0x100 : { *(.text) } .a 0x100 : { *(.a) } }' refuses "section .a at 0x100 overlaps .text"
script 'PHDRS { a PT_LOAD; }\nSECTIONS { .text : { *(.text) } :b }' refuses "section .text: no b in PHDRS"
script 'INCLUDE nowhere.inc' refuses "t.ld:1: cannot open nowhere.inc"
refuses "cannot open linker script nowhere.x" -T nowhere.x six.o
script 'OUTPUT_FORMAT(elf32-i386)' leaves "t.ld:1: OUTPUT_FORMAT(elf32-i386): not supported"
script 'SECTIONS {\n OVERLAY 0x1000 : { .a { *(.a) } } }' leaves "t.ld:2: OVERLAY: not supported"
script 'NOCROSSREFS(.a .b)' leaves "NOCROSSREFS: not supported"
script 'SECTIONS { .a : { nowhere.o(.a) } }' leaves "the file nowhere.o, which is not in the command line"
script 'SECTIONS { .a : { *(REVERSE(SORT(.a))) } }' leaves "REVERSE: not supported"
leaves "-r with -T" -r -T lma1.ld six.o

echo "nfld linker scripts: $pass passed, $fail failed"
[ "$fail" = 0 ]
