#!/usr/bin/env bash
# What is AArch64's only in nfld (scripts/nfld-aarch64.rb): its relocations, branches that reach too far, Cortex-A53's erratum 843419,
# vector functions (tests/nfld/run.sh runs this beside its own tests on arm64 Linux).
#   bash tests/nfld/aarch64.sh
set -u
here=$(cd "$(dirname "$0")" && pwd -P); repo=$(cd "$here/../.." && pwd -P)
. "$here/lib.sh"

# every kind of relocation an assembler writes, in a program that says what each gave
cat > relocs.s <<'END'
.macro fn name
.text
.globl \name
.type \name, %function
\name:
.endm
fn abs_g3
 movz x0, #:abs_g3:big
 movk x0, #:abs_g2_nc:big
 movk x0, #:abs_g1_nc:big
 movk x0, #:abs_g0_nc:big
 ret
fn abs_g1
 movz x0, #:abs_g1:number
 movk x0, #:abs_g0_nc:number
 ret
fn abs_signed
 movz x0, #:abs_g0_s:minus
 ret
fn prel_g
 movz x0, #:prel_g1:local
 movk x0, #:prel_g0_nc:local+4
 adr x1, prel_g
 add x0, x0, x1
 ldr w0, [x0]
 ret
fn literal
 ldr w0, local
 ret
fn near
 adr x0, local
 ldr w0, [x0]
 ret
fn sizes
 adrp x1, bytes
 ldrb w0, [x1, :lo12:bytes+1]
 ldrh w2, [x1, :lo12:bytes+2]
 ldr w3, [x1, :lo12:bytes+4]
 ldr x4, [x1, :lo12:bytes+8]
 ldr q0, [x1, :lo12:bytes+16]
 fmov x5, d0
 add x0, x0, x2
 add x0, x0, x3
 add x0, x0, x4
 add x0, x0, x5
 ret
fn branches
 tbz x0, #0, even
 cbz x1, even
 b odd
fn got_pair
 adrp x0, :got:shared
 ldr x0, [x0, :got_lo12:shared]
 ldr w0, [x0]
 ret
fn got_apart
 adrp x3, :got:other
 nop
 ldr x0, [x3, :got_lo12:other]
 ldr w0, [x0]
 ret
fn got_page
 adrp x3, _GLOBAL_OFFSET_TABLE_
 ldr x0, [x3, :gotpage_lo15:other]
 ldr w0, [x0]
 ret
fn tls_le
 mrs x1, tpidr_el0
 add x0, x1, :tprel_hi12:var
 add x0, x0, :tprel_lo12_nc:var
 ldr w0, [x0]
 ret
fn tls_le_mov
 mrs x1, tpidr_el0
 movz x0, #:tprel_g1:var
 movk x0, #:tprel_g0_nc:var
 ldr w0, [x1, x0]
 ret
fn tls_le_load
 mrs x1, tpidr_el0
 add x1, x1, :tprel_hi12:var
 ldr w0, [x1, :tprel_lo12_nc:var]
 ret
fn tls_ie
 mrs x1, tpidr_el0
 adrp x0, :gottprel:var
 ldr x0, [x0, :gottprel_lo12:var]
 ldr w0, [x1, x0]
 ret
fn tls_ie_other_register
 mrs x1, tpidr_el0
 adrp x3, :gottprel:var
 ldr x0, [x3, :gottprel_lo12:var]
 ldr w0, [x1, x0]
 ret
fn weak_call
 stp x29, x30, [sp, #-16]!
 mov w0, #77
 bl nowhere
 ldp x29, x30, [sp], #16
 ret
.weak nowhere
.data
.balign 8
.globl distances
distances: .xword local-distances
 .word local-distances
 .hword small
 .hword 0
 .word number
.section .rodata
.balign 16
.globl bytes
bytes: .byte 1, 2
 .hword 300
 .word 40000
 .xword 5000000
 .xword 600000000, 0
local: .word 1234
.section .tdata, "awT"
.balign 4
.zero 20
.globl var
var: .word 321
.section .note.GNU-stack,"",%progbits
END
cat > rel.c <<'END'
#include <stdio.h>
#define ALL(X) X(abs_g3) X(abs_g1) X(prel_g) X(literal) X(near) X(sizes) X(got_pair) X(got_apart) X(got_page) X(tls_le) \
  X(tls_le_mov) X(tls_le_load) X(tls_ie) X(tls_ie_other_register) X(weak_call)
#define X(n) long n(void);
ALL(X)
#undef X
int shared = 55, other = 66; long abs_signed(void); int branches(long, long); extern char distances[];
int even(void) { return 2; } int odd(void) { return 1; }
// (in another file than their uses, or the assembler would put them in itself)
__asm__(".globl big, number, minus, small\n.set big, 0x123456789abcdef0\n.set number, 0x123456\n.set minus, -5\n.set small, 0x3456");
int main(void) {
#define X(n) printf(#n " %lx\n", n());
  ALL(X)
  printf("%d %d %d %d\n", (int)abs_signed(), branches(0, 1), branches(1, 0), branches(1, 1));
  printf("%d %d %x %x\n", *(long *)distances == *(int *)(distances + 8), *(int *)(distances + *(long *)distances), *(short *)(distances + 12), *(int *)(distances + 16));
  return 0;
}
END
gcc -c relocs.s && gcc -O1 -fno-pic -c rel.c && same "relocations" gcc -static rel.o relocs.o
# (GNU ld's dynamic program jumps to address 0 in weak_call: nfld goes on, as in a static one)
gcc "${nfld[@]}" -no-pie -o new rel.o relocs.o && says "relocations -no-pie" "$(cat ref.out)" ./new || bad "relocations -no-pie: the link"
says "relocations: some values" "123456789abcdef0 123456 4d2 141" sh -c "sed -n 's/^\(abs_g3\|abs_g1\|literal\|tls_ie_other_register\) //p' new.out | tr '\n' ' ' | sed 's/ \$//'"

# branches that reach further than 128 MB, there and back, to the C library too, and between pieces of a large .text
cat > far.c <<'END'
#include <stdio.h>
#define FAR __attribute__((section("far_text"), noinline))
int near_one(int x) { return x + 1; }
FAR int far_two(int x) { puts("far"); return near_one(x) * 2; }
int main(void) { printf("%d %d\n", far_two(20), far_two(near_one(20))); return 0; }
END
gcc -O1 -fno-pic -c far.c
for mode in "" -static; do
  # shellcheck disable=SC2086
  gcc "${nfld[@]}" -no-pie $mode -Wl,--section-start=far_text=0x20000000 -o new far.o && says "far branches $mode" "far far 42 44" sh -c './new | tr "\n" " " | sed "s/ $//"' || bad "far branches $mode: the link"
done
cat > first.c <<'END'
#include <stdio.h>
int last(int); int middle(int); int first(int x) { return x + 1; }
int main(void) { printf("%d %d\n", last(1), middle(2)); return 0; }
END
echo 'int first(int); int last(int); int middle(int x) { return first(x) + last(x); }' > middle.c
echo '#include <stdio.h>
int first(int); int last(int x) { puts("last"); return first(x) * 10; }' > last.c
printf '.text\n.space 0x5000000\n.section .note.GNU-stack,"",%%progbits\n' > pad.s
gcc -O1 -c first.c middle.c last.c pad.s
for mode in -pie -static; do
  gcc "${nfld[@]}" $mode -o new first.o pad.o middle.o pad.o last.o && says "a large .text $mode" "last last 20 33" sh -c './new | tr "\n" " " | sed "s/ $//"' || bad "a large .text $mode: the link"
done
rm -f new

# erratum 843419: no adrp at the end of a page is followed by two loads that would use its page
for size in 64 0x400000; do # (a page within 1 MB: an adr; else the adrp goes to an island)
  cat > erratum.s <<END
.text
.balign 4096
.space 0xff8
.globl loads
.type loads, %function
loads:
 adrp x1, wanted
 ldr x2, [x0]
 ldr x3, [x1, :lo12:wanted]
 add x0, x2, x3
 ret
.data
.space $size
.globl wanted
.balign 8
wanted: .xword 30
.section .note.GNU-stack,"",%progbits
END
  echo '#include <stdio.h>
  long loads(long *); int main(void) { long x = 12; printf("%ld\n", loads(&x)); return 0; }' > loads.c
  gcc -O1 -c erratum.s loads.c
  first() { objdump -d --no-show-raw-insn "$1" | sed -n '/<loads>:/{n;p;}' | awk '{ print $2 }'; }
  gcc "${nfld[@]}" -mfix-cortex-a53-843419 -o new loads.o erratum.o
  says "erratum 843419, $size bytes of data" "42" ./new
  says "erratum 843419, $size: the instruction" "$([ $size = 64 ] && echo adr || echo b)" first new
  gcc "${nfld[@]}" -mno-fix-cortex-a53-843419 -o new loads.o erratum.o
  says "no erratum 843419, $size" "42 adrp" sh -c "$(declare -f first); echo \$(./new) \$(first new)"
done

# erratum 835769: a multiply-accumulate right after a load or store that it does not need goes to an island; the others and data stay
cat > multiply.s <<'END'
.text
.globl multiply
.type multiply, %function
multiply:
 mov x5, #3
 ldr x6, [x0]
 madd x1, x5, x5, x5
 ldr x7, [x0]
 madd x2, x7, x5, x5
 str x1, [x0, #8]
 msub x3, x5, x5, x1
 ldp x8, x9, [x0]
 madd x4, x9, x5, x5
 ldr x6, [x0]
 mul x10, x5, x5
 ldr d0, [x0]
 smaddl x11, w5, w5, x5
 add x0, x1, x2
 add x0, x0, x3
 add x0, x0, x4
 add x0, x0, x10
 add x0, x0, x11
 ret
 .word 0xf9400006, 0x9b0514a1
.section .note.GNU-stack,"",%progbits
END
echo '#include <stdio.h>
long multiply(long *); int main(void) { long x[2] = {10, 0}; printf("%ld\n", multiply(x)); return 0; }' > usemul.c
gcc -O1 -c multiply.s usemul.c; gcc -o ref usemul.o multiply.o
moved() { objdump -d "$1" | sed -n '/<multiply>:/,/ret/p' | grep -c '	b	'; }
for mode in -pie -static "-pie -Wl,--threads=3"; do
  # shellcheck disable=SC2086
  gcc "${nfld[@]}" $mode -Wl,--fix-cortex-a53-835769 -o new usemul.o multiply.o && says "erratum 835769 $mode" "$(./ref)" ./new
  says "erratum 835769 $mode: moved" "3" moved new
  says "erratum 835769 $mode: data stays (and the island has the same word)" "2" sh -c "objdump -s -j .text new | tr -d ' ' | grep -c '060040f9.*a114059b\|a114059b'"
done
gcc "${nfld[@]}" -o new usemul.o multiply.o; says "no erratum 835769" "0" moved new

# a function that keeps vector registers is not found at its first call, whose code does not keep them
printf '.text\n.globl vec\n.type vec, %%function\n.variant_pcs vec\nvec: mov w0, #9\n ret\n.section .note.GNU-stack,"",%%progbits\n' > vec.s
echo '#include <stdio.h>
int vec(void); int main(void) { printf("%d\n", vec()); return 0; }' > usevec.c
gcc "${nfld[@]}" -shared -o libvec.so vec.s && gcc "${nfld[@]}" -Wl,-z,lazy -o new usevec.c -L. -lvec -Wl,-rpath,'$ORIGIN' && says "a variant PCS" "9" ./new || bad "a variant PCS: the link"
says "a variant PCS: said" "2" sh -c "{ readelf -dW new | grep VARIANT_PCS; readelf --dyn-syms -W libvec.so | grep 'VARIANT_PCS.* vec'; } | wc -l | tr -d ' '"
says "a variant PCS: no lazy slot" "0" sh -c "readelf -rW new | grep -c 'JUMP_SLO.* vec'"

# branch protection: the output is marked with what all its objects are, and its PLT and far branches then land on a `bti c`
marks() { readelf -nW "$1" 2>&1 | sed -n 's/.*AArch64 feature: //p' | tr '\n' ' ' | sed 's/ $//'; }
cat > bti.c <<'END'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int far_called(int); int (*volatile through)(const char *) = puts; int (*volatile compare)(const void *, const void *);
static int order(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
int main(void) { int v[3] = {3, 1, 2}; compare = order; qsort(v, 3, sizeof v[0], compare); through("pointer"); printf("%d%d%d %d %zu\n", v[0], v[1], v[2], far_called(4), strlen("four")); return 0; }
END
# (far_called is without a landing, as gcc leaves a function that it knows only `bl` to reach)
printf '.section far_text,"ax"\n.globl far_called\n.type far_called, %%function\nfar_called: add w0, w0, #1\n ret\n.section .note.GNU-stack,"",%%progbits\n.section .note.gnu.property,"a"\n.balign 8\n.word 4, 16, 5\n.asciz "GNU"\n.word 0xc0000000, 4, 3, 0\n' > landing.s
# (the start files of some systems' C libraries are not marked)
echo '__attribute__((noreturn)) void exit(int); int main(void); __attribute__((used)) void begin(void) { exit(main()); }
__asm__(".globl _start\n.type _start, %function\n_start: bti c\n mov x29, #0\n mov x30, #0\n b begin");' > start.c
gcc -O1 -mbranch-protection=standard -c bti.c landing.s start.c; gcc -O1 -mbranch-protection=none -c -o plain.o bti.c
runner=; command -v qemu-aarch64 > /dev/null && runner="qemu-aarch64 -cpu max" # (which stops at a branch to no landing)
for mode in -no-pie "-no-pie -Wl,-z,lazy" -pie "-pie -Wl,-z,lazy"; do
  # shellcheck disable=SC2086
  gcc -nostartfiles $mode -o ref start.o bti.o landing.o
  # shellcheck disable=SC2086
  gcc "${nfld[@]}" -nostartfiles $mode -Wl,--section-start=far_text=0x20000000 -o new start.o bti.o landing.o || { bad "BTI $mode: the link"; continue; }
  says "BTI $mode: the marks" "BTI, PAC" marks new; says "BTI $mode: GNU ld's" "BTI, PAC" marks ref
  # shellcheck disable=SC2086
  says "BTI $mode" "pointer 123 5 4" sh -c './new | tr "\n" " " | sed "s/ $//"'
  # shellcheck disable=SC2086
  [ -z "$runner" ] || says "BTI $mode, enforced" "pointer 123 5 4" sh -c "$runner ./new | tr '\n' ' ' | sed 's/ \$//'"
  says "BTI $mode: the property's segment" "1" sh -c "readelf -lW new | grep -c 'GNU_PROPERTY.* 0x8\$'"
done
says "BTI: the PLT is said to have landings" "1" sh -c "readelf -dW new | grep -c BTI_PLT"
gcc "${nfld[@]}" -nostartfiles -o new start.o plain.o landing.o; says "one object is without: no marks" "" marks new
says "...and no landings" "0" sh -c "readelf -dW new | grep -c BTI_PLT"
gcc "${nfld[@]}" -nostartfiles -Wl,-z,force-bti -o new start.o plain.o landing.o 2> err; says "-z force-bti" "BTI" marks new
says "-z force-bti: a warning" "1" grep -c "plain.o: -z force-bti, but it is not marked for BTI" err
# -z pac-plt: the entries are GNU ld's (no dynamic linker here signs the slots, so nothing runs)
printf '#include <stdio.h>\nint main(void) { return puts("x"); }\n' > pac.c
for kind in none standard; do
  gcc -mbranch-protection=$kind -c pac.c && gcc -Wl,-z,pac-plt,-z,now -o ref pac.o && gcc "${nfld[@]}" -Wl,-z,pac-plt,-z,now -o new pac.o || { bad "-z pac-plt: the link"; continue; }
  entry() { objdump -d -j .plt "$1" | awk -F'\t' '/autia1716/ { n++ } { print $3 }' | tail -6; }
  says "-z pac-plt, $kind" "$(entry ref)" entry new
  says "-z pac-plt, $kind: the mark" "1" sh -c "readelf -dW new | grep -c AARCH64_PAC_PLT"
done
gcc "${nfld[@]}" -r -o rel.o bti.o landing.o && says "-r keeps the marks" "BTI, PAC" marks rel.o && gcc "${nfld[@]}" -o new rel.o && says "-r, then a program" "pointer 123 5 4" sh -c './new | tr "\n" " " | sed "s/ $//"'
gcc "${nfld[@]}" -r -o rel.o plain.o landing.o && says "-r: one is without" "" marks rel.o

# pages of 64 KB, the dynamic linker, readelf's opinion
gcc "${nfld[@]}" -o new usevec.c -L. -lvec
says "segments for pages of 64 KB" "0x10000" sh -c "readelf -lW new | awk '/LOAD/ { print \$NF }' | sort -u"
says "the dynamic linker" "/lib/ld-linux-aarch64.so.1" sh -c "readelf -lW new | sed -n 's/.*interpreter: \(.*\)\]/\1/p'"
says "readelf's warnings" "" sh -c 'readelf -aW new libvec.so 2>&1 > /dev/null'

printf '.text\n.globl _start\n_start: cbz x0, far\n.section far_text,"ax"\nfar: ret\n' > cond.s; gcc -c cond.s
refuses "relocation 280 against a local symbol does not fit" --section-start=far_text=0x20000000 cond.o
printf '.text\n.globl _start\n_start: movz x0, #:abs_g0:_start\n' > abs.s; gcc -c abs.s
refuses "needs an object compiled with -fPIC" -shared abs.o
refuses "relocation 263 against _start does not fit" abs.o
printf '.text\n.globl _start\n_start: ldr x0, [x0, :lo12:odd]\n.data\n.byte 1\nodd: .byte 2\n' > odd.s; gcc -c odd.s
refuses "its place is no multiple of 8" odd.o
leaves "-m aarch64linuxb: only" -m aarch64linuxb odd.o

echo "nfld on AArch64: $pass passed, $fail failed"
[ "$fail" = 0 ]
