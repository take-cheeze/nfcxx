#!/bin/bash
# tools/qbe-as, the x86-64 (Linux, Windows and macOS), i386, arm64 and riscv64 assembler: its objects against GNU as's (scripts/qbe-as-check.rb) for the sources in cases/
# and cases-*/, code paddings of every length, random sources, tests/il through tools/pathb-cg and Path B's output; what it must refuse; the
# library; the encoder without text (encode-*.cpp); and the driver, which uses it unless NFCXX_PATHB_AS=gas. Path B's output and the driver need the Path B harness (scripts/setup-pathb.sh).
# The x86 parts need an x86-64 host, the arm64 part an arm64 one or aarch64-linux-gnu-as (and for the program that
# is run, aarch64-linux-gnu-gcc and qemu-aarch64), and the riscv64 part the same for riscv64. The macOS part needs LLVM's clang 18, for any host
# (another version may choose other encodings).
#   tests/qbe-as/run.sh   (QBE_AS_FUZZ: random sources, default 1000; QBE_AS_SEED; JOBS)
repo=$(cd "$(dirname "$0")/../.." && pwd)
cd "$repo" || exit 1
host=$(uname -m)
gas() { "$1" --version 2> /dev/null | grep -q 'GNU assembler'; }
x86=0 arm64=0 riscv64=0
[ "$host" = x86_64 ] && gas as && x86=1
if [ "$host" = aarch64 ]; then cross=; else cross=aarch64-linux-gnu-; fi
gas "${cross}as" && arm64=1
if [ "$host" = riscv64 ]; then gas as; else gas riscv64-linux-gnu-as; fi && riscv64=1
[ $x86$arm64 != 00 ] || { echo "qbe-as: skipped (needs GNU as for x86-64 or arm64)"; exit 0; }
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
jobs=${JOBS:-$(nproc)}
bin=$(scripts/qbe-as.rb) || exit 1
fail=0
check() { # NAME FILE.s...: identical to GNU as's, none refused
  local name=$1; shift
  if out=$(scripts/qbe-as-check.rb "$@"); then echo "ok $name: $(tail -n 1 <<< "$out")"
  else echo "FAIL $name"; head -n 40 <<< "$out"; tail -n 1 <<< "$out"; fail=1; fi
}

refuses() { # ARCH [OPTION], sources on stdin: what is not certain is refused with status 3 and no object
  local refused=0 l rc
  while IFS= read -r l; do
    printf '%b\n' "$l" > "$work/r.s"; rm -f "$work/r.o"
    "$bin" --arch="$1" ${2-} -o "$work/r.o" "$work/r.s" 2> "$work/r.err"; rc=$?
    if [ $rc -ne 3 ] || [ -e "$work/r.o" ] || [ ! -s "$work/r.err" ]; then echo "FAIL not refused ($rc): $l"; fail=1; fi
    refused=$((refused + 1))
  done
  echo "ok $1${2+ $2} refusals: $refused sources"
}
lines() { # KIND AS [--subset]: random statements, right and wrong
  local out
  if out=$(tests/qbe-as/lines.rb "$1" "$2" "$bin" "$work/lines" "$seed" $((n * 100)) ${3-}); then echo "ok ${1%%:*} statements: $(tail -n 1 <<< "$out")"
  else echo "FAIL ${1%%:*} statements"; head -n 20 <<< "$out"; fail=1; fi
}
macros() { # ARCH: random programs of macros and conditionals; what they are made of varies, so a refusal is no failure
  tests/qbe-as/macros.rb "$work/macros" $((n / 2)) "$seed"
  check "$1 random macros" --arch="$1" --allow-refused "$work"/macros/*.s
  rm -r "$work/macros"
}
n=${QBE_AS_FUZZ:-1000}; seed=${QBE_AS_SEED:-1}
codegen=$(ruby scripts/pathb-cg.rb)
fuzz() { # ARCH: random sources in $work/fuzz-ARCH
  seq 0 $((jobs - 1)) | xargs -P "$jobs" -I{} sh -c "scripts/qbe-as-fuzz.rb --arch=$1 '$work/fuzz-$1/{}' $(((n + jobs - 1) / jobs)) \$(($seed * 1000 + {}))"
}
il_tests() { # TARGET: what tools/pathb-cg makes of the IL's tests, in $work/il-TARGET (what a target does not take is left out)
  mkdir "$work/il-$1"
  { for f in tests/il/*.ssa tests/pathb-cg/cases/*.ssa; do
    "$codegen" -t "$1" "$f" > "$work/il-$1/$(basename "$f").s" 2> /dev/null || rm -f "$work/il-$1/$(basename "$f").s"
  done; } 2> /dev/null
}
encoder() { # ARCH AS OBJCOPY [OPTION...]: ARCH-encode.h without text gives the bytes GNU as gives the same instructions
  local out a=$1 as=$2 objcopy=$3 e=$work/enc-$1; shift 3
  if out=$("${CXX:-g++}" -std=c++17 -O1 -Wall -Wextra "tests/qbe-as/encode-$a.cpp" -o "$e" && "$e" "$e.bin" "$e.s") &&
     "$as" "$@" "$e.s" -o "$e.o" 2> "$e.err" && "$objcopy" -O binary -j .text "$e.o" "$e.gas" && cmp "$e.bin" "$e.gas"; then
    echo "ok $a encoder: $out"
  else echo "FAIL $a encoder: $out"; grep Error "$e.err" | head; fail=1; fi
}
driver_builds() { # pathb-cc.rb in a tree of its own, where it has to build the assembler and tools/pathb-cg
  local t=$work/tree c=scripts/pathb-cc.rb i pids=() ok=1
  mkdir -p "$t/build" "$t/tools" "$t/no-c++"
  cp -r scripts "$t/scripts"; cp -r tools/qbe-as tools/pathb-cg "$t/tools/"; ln -s "$repo/build/pathb" "$t/build/"
  for i in "$repo"/*; do [ -e "$t/$(basename "$i")" ] || ln -s "$i" "$t/"; done
  export PATHB_CPFE=${PATHB_CPFE:-$repo/build/pathb/cmake/bin/cpfe}
  printf '#!/bin/sh\necho "$0" >> "%s/cxx.log"\nexit 1\n' "$t" > "$t/no-c++/c++"; chmod +x "$t/no-c++/c++"
  # no C++ compiler: an error that says so; a build that failed is not tried again
  for i in 1 2; do
    if PATH="$t/no-c++:$PATH" "$t/$c" -c "$work/a.cc" -o "$t/none$i.o" 2> "$t/err" || ! grep -q "needs a C++17 compiler" "$t/err"; then ok=0; fi
  done
  [ ! -e "$t/build/pathb-cg/pathb-cg" ] && [ -e "$t/build/pathb-cg/pathb-cg.failed" ] || ok=0
  [ "$(wc -l < "$t/cxx.log")" -le "$(ls tools/pathb-cg/*.cpp tools/qbe-as/*.cpp | wc -l)" ] || ok=0
  cp "$codegen" "$t/build/pathb-cg/"   # (newer than the sources)
  # with the code generator alone: it writes the object itself, and the assembler is not built
  PATH="$t/no-c++:$PATH" "$t/$c" -c "$work/a.cc" -o "$t/o.o" 2> "$t/err" && [ ! -s "$t/err" ] && [ ! -e "$t/build/qbe-as/qbe-as.failed" ] &&
    cmp "$work/a.qbe-as.o" "$t/o.o" || ok=0
  # by way of the assembly (--keep), and no compiler for the assembler: cc assembles, but not when qbe-as is asked for
  PATH="$t/no-c++:$PATH" "$t/$c" --keep="$t/keep" -c "$work/a.cc" -o "$t/o.o" 2> "$t/err" && [ ! -s "$t/err" ] && [ -e "$t/build/qbe-as/qbe-as.failed" ] || ok=0
  NFCXX_PATHB_AS=qbe-as "$t/$c" --keep="$t/keep" -c "$work/a.cc" -o "$t/o.o" 2> /dev/null && ok=0
  rm "$t/build/pathb-cg/pathb-cg"
  [ $ok = 1 ] || { echo "FAIL the driver without a C++ compiler"; cat "$t/err"; fail=1; }
  # several compiles at once (--keep: with the assembler as well) build them once, with c++ and not CXX
  ok=1; rm -f "$t/build/qbe-as/qbe-as.failed" "$t/build/pathb-cg/pathb-cg.failed"
  for i in 1 2 3 4; do CXX=/nonexistent "$t/$c" --keep="$t/keep$i" -c "$work/a.cc" -o "$t/$i.o" & pids+=($!); done
  for i in "${pids[@]}"; do wait "$i" || ok=0; done
  [ -x "$t/build/qbe-as/qbe-as" ] && ! compgen -G "$t/build/qbe-as/tmp*" > /dev/null || ok=0
  for i in 1 2 3 4; do cmp "$work/a.qbe-as.o" "$t/$i.o" || ok=0; done
  [ $ok = 1 ] && echo "ok driver builds" || { echo "FAIL the driver's builds"; fail=1; }
}
library() { # FILE.s...: the library makes the command's objects, from a C host and 8 threads
  local lib s o args=()
  if ! lib=$(ruby scripts/qbe-as.rb --lib) || ! "${CC:-cc}" -O1 -Wall -o "$work/lib" tests/qbe-as/lib.c -ldl -lpthread; then
    echo "FAIL library: not built"; fail=1; return
  fi
  for s; do
    o=$work/lib.$(basename "$s").o
    "$bin" -o "$o" "$s" && args+=("$s" "$o")
  done
  if [ ${#args[@]} -gt 0 ] && "$work/lib" "$lib" "${args[@]}"; then echo "ok library"; else echo "FAIL library"; fail=1; fi
  [ "$(nm -D --defined-only "$lib" | awk '{print $3}')" = qbe_as_object ] || { echo "FAIL the library exports more than qbe_as_object"; fail=1; }
}

program_out=$(printf 'big 3\nbig 4\n3 5 4.5')
program() { # a C++ program: $work/a.cc, which prints $program_out
  cat > "$work/a.cc" <<'C'
#include <stdexcept>
#include <string>
#include <cstdio>
thread_local int count;
struct D { ~D() { count++; } };
int f(int i) { D d; if (i > 2) throw std::runtime_error("big " + std::to_string(i)); return i; }
int main() {
  int s = 0;
  for (int i = 0; i < 5; i++)
    try { s += f(i); } catch (const std::exception &e) { puts(e.what()); }
  printf("%d %d %g\n", s, count, s * 1.5);
}
C
}

# a program with thread-local data, which prints 650 81.25
cat > "$work/p.ssa" <<'Q'
thread data $t = { w 40 }
data $f = { b "%d %g\n", b 0 }
function w $g(w %n) {
@start
	%c =w csltw %n, 2
	jnz %c, @one, @more
@one
	ret %n
@more
	%a =w sub %n, 1
	%b =w sub %n, 2
	%x =w call $g(w %a)
	%y =w call $g(w %b)
	%r =w add %x, %y
	ret %r
}
export function w $main() {
@start
	%v =w loadw thread $t
	%x =w call $g(w 15)
	%s =w add %v, %x
	%d =d swtof %s
	%e =d div %d, d_8
	%r =w call $printf(l $f, ..., w %s, d %e)
	ret 0
}
Q
arm64_tests() {
  check "arm64 cases" --arch=arm64 tests/qbe-as/cases-arm64/*.s tests/qbe-as/cases-any/*.s
  lines atomics "${cross}as"
  lines sve "${cross}as" --subset
  encoder arm64 "${cross}as" "${cross}objcopy"
  fuzz arm64
  check "arm64 random sources" --arch=arm64 "$work"/fuzz-arm64/*/*.s
  refuses arm64 <<'L'
\tfrobnicate x0
\tmov x0, w1
\tmov w0, #0x12345
\tadd x0, x0, #4097
\tadd x0, x0, foo
\tand x0, x1, #5
\tldr x0, [x1, #-257]
\tldr x0, =1.5
\tldr x0, =a-b
\tldr q0, =5
\tldp x29, x30, [sp], 512
\tldr w0, [x1, x2, lsl #3]
\tmovk w0, 1, lsl 32
\tprfm 24, [x0, x1]
\tldadd w0, w1, [x2]
\tcrc32b w0, w1, w2
\tadd z0.b, z1.b, z2.b
\t.arch armv8.1-a\n\tldadd x0, w1, [x2]
\tadrp x0, :lo12:foo
\tadd x0, x0, #:foo:bar
\tb 1f
\tcbz x0, #8
\tnop # not a comment
\t.byte 1\n\tnop
\t.byte 1\n\t.balign 8\n\tnop
\t.arch armv7-a
\tmovl %eax, %ecx
$x:\tnop
f:\t.cfi_startproc\n\t.cfi_offset r0, 8\n\t.cfi_endproc
L
  il_tests arm64
  check "tests/il for arm64" --arch=arm64 "$work"/il-arm64/*.s
  # a program: exceptions through its tables, thread-local data
  local run=
  if [ -n "$cross" ]; then
    command -v "${cross}gcc" > /dev/null && command -v qemu-aarch64 > /dev/null || { echo "qbe-as: no arm64 program is run (no ${cross}gcc or qemu-aarch64)"; return; }
    run="qemu-aarch64 -L /usr/aarch64-linux-gnu"
  fi
  "$codegen" -t arm64 "$work/p.ssa" > "$work/a64.s" && "$bin" --arch=arm64 -o "$work/a64.o" "$work/a64.s" &&
    "${cross}gcc" "$work/a64.o" -o "$work/a64" && [ "$($run "$work/a64")" = "650 81.25" ] && echo "ok arm64 program" || { echo "FAIL arm64 program"; fail=1; }
  # the driver: C++ with exceptions
  [ -x "${PATHB_CPFE:-build/pathb/cmake/bin/cpfe}" ] || return
  program
  PATHB_QBE_TARGET=arm64 NFCXX_PATHB_AS=qbe-as scripts/pathb-cc.rb --keep="$work/a64cc" -c "$work/a.cc" -o "$work/a64cc.o" &&
    "${cross}g++" "$work/a64cc.o" -o "$work/a64cc.out" && [ "$($run "$work/a64cc.out")" = "$program_out" ] || { echo "FAIL arm64 driver"; fail=1; }
  check "arm64 driver" --arch=arm64 "$work"/a64cc/*.s
}
mingw64_tests() { # Windows x64
  check "mingw64 cases" --arch=mingw64 tests/qbe-as/cases-mingw64/*.s
  tests/qbe-as/coff.rb "$work/coff" "$n" "$seed"
  check "mingw64 random sources" --arch=mingw64 --allow-refused "$work"/coff/*.s
  refuses x86_64 --format=coff <<'L'
\t.weak foo
\t.type foo, @function
\t.scl 2
\t.seh_proc f\nf:\tnop
\t.seh_pushreg %rbx
\t.seh_proc f\n\t.seh_setframe %rbp, 8\n\t.seh_endproc
\tcall foo@PLT
\tmovq foo@GOTPCREL(%rip), %rax
\t.section .debug_info,"dr"
\t.section .foo,"q"
\t.section .foo,"dr"\n\t.section .foo,"x"
\t.cfi_startproc
\t.loc 1 2
\t.linkonce maybe
\tcall x\n\t.section .text$f,"x"\n\t.linkonce\n\tnop\nx:\tnop
\t.quad a-b
L
  il_tests amd64_win
  sed -i -E '/^\s*\.(type|size)\s/d' "$work"/il-amd64_win/*.s # (which scripts/pathb-ssa-build leaves out)
  check "tests/il for mingw64" --arch=mingw64 "$work"/il-amd64_win/*.s
}
macos_tests() { # ARCH: Mach-O, against clang's assembler
  local a=$1 f t=arm64_apple cases="agg_union eh_basic tls_dyn alias_attr"
  if [ "$a" = arm64 ]; then
    fuzz arm64
    # (statements without a symbol: one that no file defines is an error, or none, by its name)
    cat "$work"/fuzz-arm64/*/*.s | grep -E '^\s+[a-z]' | grep -vE '[:"=]|\.L|\b(wk|ext|hid|loc|glob)' > "$work/lines.txt"
  else
    t=amd64_apple cases="hosted_cstdio pure_call_store_loop eh_basic"
    "${CXX:-g++}" -std=c++17 -O1 tests/qbe-as/encode-x86.cpp -o "$work/encode" && "$work/encode" "$work/enc.bin" "$work/enc.s" > /dev/null && grep -v '^\s*\.' "$work/enc.s" > "$work/lines.txt"
  fi
  check "macos $a cases" --arch=macos-$a tests/qbe-as/cases-macos-$a/*.s
  lines "macos-$a:$work/lines.txt" clang --subset
  tests/qbe-as/macho.rb $a "$work/macho" "$n" "$seed"
  check "macos $a random sources" --arch=macos-$a --allow-refused "$work/macho"/*.s
  il_tests $t
  check "tests/il for macos $a" --arch=macos-$a "$work/il-$t"/*.s
  if [ -x "${PATHB_CPFE:-build/pathb/cmake/bin/cpfe}" ]; then
    for f in $cases; do
      PATHB_QBE_TARGET=$t NFCXX_PATHB_AS=qbe-as scripts/pathb-cc.rb --keep="$work/pathb/$f" -c "tests/pathb-qbe/cases/$f.cpp" -o "$work/$f.o" 2> "$work/pathb.err" &&
        [ "$(od -An -tx4 -N4 "$work/$f.o")" = " feedfacf" ] || { echo "FAIL macos $a driver: $f"; head -n 3 "$work/pathb.err"; fail=1; }
    done
    check "Path B for macos $a" --arch=macos-$a "$work"/pathb/*/*.s
  fi
}
macos_arm64_tests() {
  macos_tests arm64
  refuses arm64 --format=macho <<'L'
\t.type _f, %function
\t.section .rodata,"a"
\t.section __TEXT,__foo,unknown_type
\t.section __TEXT,__text\n\t.section __TEXT,__text,cstring_literals
\tldr x0, =5
\tadd x0, x0, :lo12:_f
\tadrp x0, _f
\tldp x0, x0, [x1]
\tstr x1, [x1], #8
\t.quad _a-_b
\tbl Lnone
\tadrp x0, _f@gotpage+8
\t.weak _f
_f:\t.cfi_startproc\n\tret
L
}
macos_x86_64_tests() {
  macos_tests x86_64
  refuses x86_64 --format=macho <<'L'
\t.size _f, 1
\t.section .text
_f:\t.cfi_startproc\n\tret
\tcallq _f@PLT
\tvaddps %zmm1, %zmm2, %zmm3
\tvaddps %ymm9, %ymm1, %ymm2
\t.set _a, _b
\t.previous
L
  # no shift by the width of the type or more while it writes one (Path B's checks stop such a program)
  if "${CXX:-g++}" -std=c++17 -O1 -fsanitize=shift -fno-sanitize-recover=shift $(ls tools/qbe-as/*.cpp | grep -v '/lib\.cpp$') -o "$work/shift" 2> /dev/null; then
    "$work/shift" --arch=arm64 --format=macho -o "$work/s.o" tests/qbe-as/cases-macos-arm64/aliases.s || { echo "FAIL Mach-O: a shift"; fail=1; }
  fi
  "$bin" --arch=riscv64 --format=macho -o "$work/r.o" tests/qbe-as/cases-macos-arm64/aliases.s 2> /dev/null; [ $? -eq 3 ] || { echo "FAIL Mach-O for riscv64 is not refused"; fail=1; }
}
code16_tests() { # i386: 16-bit code after .code16gcc
  lines code16 as --subset
  fuzz i386
  tests/qbe-as/code16.rb "$work/fuzz-i386" "$work/lines"
  check "16-bit random sources" --arch=i386 "$work"/fuzz-i386/*/*.s
  mkdir "$work/nops"
  ruby -e '(2..7).each { |p| File.write("#{ARGV[0]}/#{p}.s", "\t.code16gcc\n" + (1...(1 << p)).map { |n| "\t.p2align #{p}\n\t.skip #{n}, 0x90\n#{"\tret\n" if n % 5 == 0}" }.join + "\t.p2align #{p}\n") }' "$work/nops"
  check "16-bit paddings" --arch=i386 "$work"/nops/*.s
  refuses i386 <<'L'
\t.code16
\t.code16gcc\n\tmovl (%bx,%si), %eax
\t.code16gcc\n\tmovl 0x123456, %eax
\t.code16gcc\n\tiret
\t.code16gcc\n\tpush %ds
\t.code16gcc\n\tpush $65535
\t.code16gcc\n\tcall foo@PLT
\t.code16gcc\n\tmovaps %xmm0, %xmm1
\t.code16gcc\n\trep ret
\tmovw %ax, %cs
\tmovl %cr1, %eax
\tin %dx
L
  if [ -x "${PATHB_CPFE:-build/pathb/cmake/bin/cpfe}" ]; then
    for f in tests/pathb-i386/cases/*.c; do
      NFCXX_PATHB_AS=qbe-as scripts/pathb-cc.rb --i386 --regparm=3 --m16 --keep="$work/pathb" -c "$f" -o "$work/$(basename "$f").o" 2> "$work/err" || { echo "FAIL 16-bit driver: $f"; head -n 3 "$work/err"; fail=1; }
    done
    check "Path B in 16-bit code" --arch=i386 "$work"/pathb/*.s
  fi
}
i386_tests() {
  check "i386 cases" --arch=i386 tests/qbe-as/cases-i386/*.s tests/qbe-as/cases-any/*.s
  lines avx512-i386 as
  lines system-i386 as --subset
  fuzz i386
  check "i386 random sources" --arch=i386 "$work"/fuzz-i386/*/*.s
  refuses i386 <<'L'
\tmovq %rax, %rbx
\tmovl (%rax), %eax
\tmovl foo(%rip), %eax
\tmovb %sil, %al
\tmovl %r8d, %eax
\taddps %xmm8, %xmm0
\tpushq $1
\tcqto
\tcmpq $1, (%eax)
\tcvtsi2sdq (%eax), %xmm0
\tmovl foo@GOT(%ebx), %eax
\taddl $_GLOBAL_OFFSET_TABLE_, %ebx
\tmovw (%bx), %ax
\t.code16
\t.code64
\t.quad foo
L
  il_tests i386
  check "tests/il for i386" --arch=i386 "$work"/il-i386/*.s
  [ -x "${PATHB_CPFE:-build/pathb/cmake/bin/cpfe}" ] || return
  local c o=()
  for c in tests/pathb-i386/cases/{basic,calls,misc}.c; do
    for o in "" --regparm=3 -g; do
      NFCXX_PATHB_AS=qbe-as scripts/pathb-cc.rb --i386 $o --keep="$work/i386$o" -c "$c" -o "$work/i386.o" && [ "$(od -An -tx1 -j4 -N1 "$work/i386.o")" = " 01" ] ||
        { echo "FAIL i386 driver: $c $o"; fail=1; }
    done
  done
  check "Path B's output for i386" --arch=i386 "$work"/i386*/*.s
}
compressed() { # every mnemonic that may have a compressed form, with registers and constants on both sides of its limits
  ruby -e '
    r = %w[zero ra sp t0 s0 a0 a5 s3]
    i = [0, 1, -1, 4, 8, 16, 31, 32, -32, -33, 48, 64, -16, -512, 496, 512, 1008, 1020, 1024]
    %w[add addi addiw addw and andi or ori xor].product(r, r, i) { |m, *o| puts "#{m} #{o.join(", ")}" }
    %w[add addw sub subw and or xor sll mul].product(r, r, r) { |m, *o| puts "#{m} #{o.join(", ")}" }
    %w[sll srl sra slli srli srai slliw].product(r, r, [0, 1, 31]) { |m, *o| puts "#{m} #{o.join(", ")}" }
    %w[slli srli srai].product(r, [32, 63]) { |m, a, n| puts "#{m} #{a}, #{a}, #{n}" }
    wide = i + [4096, -4096, 31 << 12, 32 << 12, -32 << 12, -33 << 12, 0x12345, -1 << 31, 0x800, 1 << 32, 0x123400000001, -1 << 63]
    r.product(wide) { |a, n| puts "li #{a}, #{n}" }
    r.product([0, 1, 31, 32, 0xfffff, 0xfffe0, 0xfffdf]) { |a, n| puts "lui #{a}, #{n}" }
    %w[mv not neg sext.w sext.h zext.b zext.w seqz jalr].product(r, r) { |m, *o| puts "#{m} #{o.join(", ")}" }
    r.product(r) { |a, b| puts "jalr #{a}, #{b}, 0", "jalr #{a}, 0(#{b})" }
    at = [0, 4, 8, 60, 64, 120, 124, 128, 248, 252, 256, 504, 508, 512, -8, 2]
    %w[lw ld sw sd lwu lb].product(r, at, r) { |m, a, n, b| puts "#{m} #{a}, #{n}(#{b})" }
    %w[flw fld fsw fsd].product(%w[ft0 fs0 fa5 fs2], at, r) { |m, a, n, b| puts "#{m} #{a}, #{n}(#{b})" }
    r.each { |a| puts "jr #{a}", "jalr #{a}" }
    puts "nop", "ret", "ebreak"'
}
riscv64_tests() {
  local c=riscv64-linux-gnu-
  [ "$host" != riscv64 ] || c=
  encoder riscv64 "${c}as" "${c}objcopy" -march=rv64gcv -mno-relax
  check "riscv64 cases" --arch=riscv64 tests/qbe-as/cases-riscv64/*.s tests/qbe-as/cases-any/*.s
  check "riscv64 cases without compressed instructions" --arch=riscv64 --as-opt=-mno-relax --allow-refused tests/qbe-as/cases-riscv64/*.s
  fuzz riscv64
  check "riscv64 random sources" --arch=riscv64 "$work"/fuzz-riscv64/*/*.s
  check "riscv64 random sources without compressed instructions" --arch=riscv64 --as-opt=-mno-relax "$work"/fuzz-riscv64/*/*.s
  compressed > "$work/compressed.s"
  check "riscv64 compressed forms" --arch=riscv64 "$work/compressed.s"
  refuses riscv64 <<'L'
\tfrobnicate a0
\tadd a0, a1
\tadd a0, a1, 2048
\tadd a0, a1, foo
\tsub a0, a1, 1
\tslliw a0, a1, 32
\tlw a0, 2048(a1)
\tsw a0, foo
\tlw zero, foo
\tfadd.d a0, fa0, fa1
\tfadd.d fa0, fa1, fa2, foo
\tlui a0, 0x100000
\tlui a0, %lo(foo)
\taddi a0, a0, %foo(bar)
\tlla zero, foo
\tla a0, foo
\tc.nop
\tvadd.vv v1, v2, v3
\tcsrr a0, mstatus
\tj 1f
\t.option rvc
\tbeqz a0, 8
\t.byte 1\n\tnop
\t.uleb128 a-b
\t.sleb128 a-b
\t.data\n\tnop
\t.short foo
\t.set ., 4
\t.globl .L
.Lx:\t.size .Lx, foo
x:\tlui a0, %tprel_hi(x)
f:\t.cfi_startproc\n\t.cfi_offset f32, 8\n\t.cfi_endproc
\t.file 1 "a.c"\n\t.loc 1 1\n\tnop
L
  il_tests rv64
  rm -f "$work/il-rv64/tls.ssa.s" # refused: %tprel_hi(i)+3 has GNU as add i's own offset twice
  check "tests/il for riscv64" --arch=riscv64 "$work"/il-rv64/*.s
  local run= c=
  if [ "$host" != riscv64 ]; then
    c=riscv64-linux-gnu-
    command -v ${c}gcc > /dev/null && command -v qemu-riscv64 > /dev/null || { echo "qbe-as: no riscv64 program is run (no ${c}gcc or qemu-riscv64)"; return; }
    run="qemu-riscv64 -L /usr/riscv64-linux-gnu"
  fi
  "$codegen" -t rv64 "$work/p.ssa" > "$work/rv.s" && "$bin" --arch=riscv64 -o "$work/rv.o" "$work/rv.s" &&
    ${c}gcc "$work/rv.o" -o "$work/rv" && [ "$($run "$work/rv")" = "650 81.25" ] && echo "ok riscv64 program" || { echo "FAIL riscv64 program"; fail=1; }
  # the driver: qbe-as by default, whose object is that of cc -c
  [ -x "${PATHB_CPFE:-build/pathb/cmake/bin/cpfe}" ] || return
  printf '#include <stdio.h>\nint f(int n) { return n < 2 ? n : f(n - 1) + f(n - 2); }\nint main(void) { printf("%%d %%g\\n", f(20), f(3) * 1.5); }\n' > "$work/rv.c"
  mkdir "$work/rvcc"; printf '#!/bin/sh\necho cc >> "%s/rvcc.log"\nexec "%s" "$@"\n' "$work" "$(command -v ${c}gcc)" > "$work/rvcc/cc"; chmod +x "$work/rvcc/cc"
  local ok=1
  PATHB_QBE_TARGET=rv64 PATH="$work/rvcc:$PATH" NFCXX_PATHB_AS= scripts/pathb-cc.rb --keep="$work/rvs" -c "$work/rv.c" -o "$work/rvd.o" && [ ! -e "$work/rvcc.log" ] || ok=0
  PATHB_QBE_TARGET=rv64 PATH="$work/rvcc:$PATH" NFCXX_PATHB_AS=gas scripts/pathb-cc.rb -c "$work/rv.c" -o "$work/rvg.o" && [ -e "$work/rvcc.log" ] || ok=0
  for f in rvd rvg; do ${c}gcc "$work/$f.o" -o "$work/$f" && [ "$($run "$work/$f")" = "6765 3" ] || ok=0; done
  check "riscv64 driver's assembly" --arch=riscv64 "$work"/rvs/*.s
  [ $ok = 1 ] && echo "ok riscv64 driver" || { echo "FAIL riscv64 driver"; fail=1; }
}
part() { # NAME: its tests, beside the others, in a directory of their own
  mkdir "$work/$1"; cp "$work/p.ssa" "$work/lines" "$work/$1/"
  (work=$work/$1; "$1_tests"; echo $fail > "$work/status") > "$work/$1.log" 2>&1 & parts+=("$1:$!")
}
"${CXX:-g++}" -std=c++20 -O1 -Wall tests/qbe-as/lines.cpp $(ls tools/qbe-as/*.cpp | grep -v '/main\.cpp$\|/lib\.cpp$') -o "$work/lines" || exit 1
parts=()
[ $arm64 = 1 ] && part arm64 || echo "qbe-as: no GNU as for arm64: that part is skipped"
[ $riscv64 = 1 ] && part riscv64 || echo "qbe-as: no GNU as for riscv64: that part is skipped"
[ $x86 = 1 ] && { part i386; part code16; }
mingw=0; gas x86_64-w64-mingw32-as && mingw=1
[ $mingw = 1 ] && part mingw64 || echo "qbe-as: no MinGW GNU as: that part is skipped"
macos=0; clang --version 2> /dev/null | grep -q '^\(Ubuntu \|Debian \)\?clang version 18\.' && macos=1
[ $macos = 1 ] && { part macos_arm64; part macos_x86_64; } || echo "qbe-as: no clang 18: the macOS part is skipped"
finish() { # what the parts say
  for i in "${parts[@]}"; do
    wait "${i#*:}" 2> /dev/null   # (bash forgets a process whose number a later one gets)
    [ "$(cat "$work/${i%:*}/status")" = 0 ] || fail=1
    cat "$work/${i%:*}.log"
  done
}
if [ $x86 = 0 ]; then
  library tests/qbe-as/cases-arm64/*.s
  finish
  [ $fail = 0 ] && echo "qbe-as: ok"
  exit $fail
fi

check cases tests/qbe-as/cases/*.s tests/qbe-as/cases-any/*.s
lines avx512 as
lines system as --subset
macros x86_64
check "without relaxed GOT relocations" --as-opt=-mrelax-relocations=no tests/qbe-as/cases/*.s
check "--noexecstack" --as-opt=--noexecstack tests/qbe-as/cases/*.s
mkdir "$work/nops" "$work/pathb"
ruby -e '(4..10).each { |p| File.write("#{ARGV[0]}/#{p}.s", (1...(1 << p)).step(p > 7 ? 3 : 1).map { |n| "\t.p2align #{p}\n\t.skip #{n}, 0x90\n#{"\tret\n" if n % 5 == 0}" }.join + "\t.p2align #{p}\n") }' "$work/nops"
check paddings "$work"/nops/*.s
fuzz x86_64
check "random sources" "$work"/fuzz-x86_64/*/*.s

refuses x86_64 <<'L'
\troundss $-128, %xmm7, %xmm7
\tshldq $-1, %r10, %r15
\tint $-1
\t.macro foo\n\tnop
\t.macro foo\n\tnop\n\t.endm\n\tfoo 1
\t.macro foo a\n\tnop\n\t.endm\n\tfoo 1 + 2
\t.macro foo a:req\n\tnop\n\t.endm\n\tfoo
\t.macro foo\n\tfoo\n\t.endm\n\tfoo
\t.rept 2\n\tnop
\t.endm
\t.exitm
\t.altmacro
\t.if 1\n\tnop
\t.if foo\n\t.endif
\t.else
\t.endif
\t.if 0\n\t.else\n\t.else\n\t.endif
\t.error \"x\"
\t.set x, y\n\t.set x, z
\tvaddps %xmm1, %xmm2, %xmm3{%k0}
\tvaddps %xmm1, %xmm2, %xmm3{z}
\tvaddps (%rax){1to8}, %xmm2, %xmm3
\tvaddps {rn-sae}, %ymm1, %ymm2, %ymm3
\tfrobnicate %eax
\tmovl %rax, %ecx
\tmovl $1, (%rax,%rsp)
\tadd $1, (%rax)
\tmovb $300, %al
\tmovq $x@foo, %rax
\t.quad a-b
\tjmp 1f
\t.cfi_def_cfa_offset 8
f:\t.cfi_startproc
a:\na:
\t.ascii "abc
\tnop junk, , 
\tjmp+ x
\t.quad
\t.size x, 4
x:\t.size x, 4\n\t.size x, 5
.data:
x:\tmovl %fs:x@tpoff, %eax
\t.section .rodata.cst8,"aM",@progbits,8\n\t.long 1
\t.file 1 "a.c"\n\t.data\n\t.loc 1 1\n\tnop
\tvcvtpd2ps (%rax), %xmm0
L
"$bin" --32 -o "$work/r.o" tests/qbe-as/cases/dwarf.s 2> /dev/null; [ $? -eq 3 ] || { echo "FAIL --32 is not refused"; fail=1; }

encoder x86 as objcopy
library tests/qbe-as/cases/*.s

il_tests amd64_sysv
check "tests/il" "$work"/il-amd64_sysv/*.s

if [ -x "${PATHB_CPFE:-build/pathb/cmake/bin/cpfe}" ]; then
  ls tests/cases/*.cpp | awk 'NR % 8 == 0' | xargs -P "$jobs" -I{} sh -c \
    'b=$(basename {}); scripts/pathb-cc.rb --keep="$0/$b" $(expr "$b" : "qbe_e" > /dev/null && echo --pic) {} -o "$0/$b.o" > /dev/null 2>&1' "$work/pathb"
  check "Path B's output" "$work"/pathb/*/*.s

  # the driver: the objects are the same with both assemblers, also for a file that falls back
  program
  printf 'int f(int x) { __asm__(".altmacro\\n.macro foo\\nnop\\n.endm\\nfoo"); return x + 1; }\n' > "$work/m.cc"
  for t in a m; do
    for as in gas qbe-as ""; do
      NFCXX_PATHB_AS=$as scripts/pathb-cc.rb -c "$work/$t.cc" -o "$work/$t.$as.o" || { echo "FAIL $t with NFCXX_PATHB_AS=$as"; fail=1; }
    done
    cmp <(objdump -srd "$work/$t.gas.o" | tail -n +3) <(objdump -srd "$work/$t.qbe-as.o" | tail -n +3) || { echo "FAIL $t: the objects differ"; fail=1; }
    cmp "$work/$t.qbe-as.o" "$work/$t..o" || { echo "FAIL $t: qbe-as is not the default"; fail=1; }
  done
  "${CXX:-g++}" "$work/a.qbe-as.o" -o "$work/a" && [ "$("$work/a")" = "$program_out" ] || { echo "FAIL the program"; fail=1; }
  # file-scope asm is taken too (its text has no NUL)
  printf '__asm__(".globl fs\\nfs: ret\\n");\nvoid fs(void);\nint g(void) { fs(); return 1; }\n' > "$work/fs.c"
  scripts/pathb-cc.rb --keep="$work/fs" -c "$work/fs.c" -o "$work/fs.o" && "$bin" -o "$work/fs2.o" "$work"/fs/*.s || { echo "FAIL file-scope asm"; fail=1; }
  # the default is this assembler: cc runs for the file that it refuses only
  mkdir "$work/bin"; printf '#!/bin/sh\necho cc >> "%s/cc.log"\nexec "%s" "$@"\n' "$work" "$(command -v cc)" > "$work/bin/cc"; chmod +x "$work/bin/cc"
  runs_cc() { rm -f "$work/cc.log"; PATH="$work/bin:$PATH" env "$1" scripts/pathb-cc.rb -c "$2" -o "$work/o.o"; [ -e "$work/cc.log" ]; }
  runs_cc NFCXX_PATHB_AS= "$work/a.cc" && { echo "FAIL the default runs cc"; fail=1; }
  runs_cc NFCXX_PATHB_AS=gas "$work/a.cc" || { echo "FAIL NFCXX_PATHB_AS=gas does not run cc"; fail=1; }
  runs_cc NFCXX_PATHB_AS= "$work/m.cc" || { echo "FAIL a refused file does not go to cc"; fail=1; }
  driver_builds
  NFCXX_PATHB_AS=other scripts/pathb-cc.rb -c "$work/a.cc" -o "$work/o.o" 2> /dev/null && { echo "FAIL an unknown NFCXX_PATHB_AS is taken"; fail=1; }
  [ $fail = 0 ] && echo "ok driver"
fi
finish
[ $fail = 0 ] && echo "qbe-as: ok"
exit $fail
