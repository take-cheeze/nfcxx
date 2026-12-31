#!/bin/bash
# tools/pathb-cg for arm64 and riscv64 Linux: the tests of the IL (tests/il) and those in cases/, random functions (fuzz.rb) whose results have to be those
# of the C++ that il-c.rb makes of them, random signatures (abi.rb) whose callers and callees are the C compiler's too, jump tables, and the
# stack guard. On that machine, or on x86-64 with its cross compiler (aarch64-linux-gnu-gcc, riscv64-linux-gnu-gcc) and qemu.
# arm64_apple and amd64_apple are macOS: there, or on Linux as that processor is, with clang besides (apple-cc.rb).
# amd64_win is Windows: on x86-64 Linux with MinGW-w64's gcc (win-cc.rb) and Wine (win-run.sh).
# i386 and i386_regparm3 are 32-bit x86: on x86-64 Linux with gcc -m32, which needs no 32-bit C library (ia32-cc.rb).
# csky and csky_fpu are C-SKY's CK803: on Linux with CSKY_CC, a csky-elf-gcc, and CSKY_QEMU, XuanTie's qemu-cskyv2 (csky-cc.rb).
# rv32 and rv32i are 32-bit RISC-V with and without the M extension, rv32f and rv32d with hardware floats (ilp32f, ilp32d): on Linux
# with RV32_CC, a riscv32-none-elf-gcc (or xPack's riscv-none-elf-gcc) with newlib, and qemu-riscv32 (rv32-cc.rb).
# mips_psp is the PSP's Allegrex: on x86-64 Linux with PSP_CC, pspdev's psp-gcc (psp-cc.rb), and PSP_EMU, PPSSPP's ppsspp-headless (psp-run.sh).
#   tests/pathb-cg/cross.sh arm64|rv64|arm64_apple|amd64_apple|amd64_win|i386|i386_regparm3|rv32|rv32i|rv32f|rv32d|csky|csky_fpu|mips_psp   (PATHB_CG_FUZZ: random programs of 8 functions, default 200; PATHB_CG_SEED; JOBS)
cd "$(dirname "$0")/../.." || exit 1
repo=$PWD
arch=${1:-arm64}
case $arch in arm64) cpu=aarch64 ;; rv64) cpu=riscv64 ;; arm64_apple) cpu=aarch64 ;; amd64_apple | amd64_win | i386 | i386_regparm3) cpu=x86_64 ;; csky*) cpu=csky ;; rv32*) cpu=riscv32 ;; mips_psp) cpu=x86_64 ;; *) echo "usage: $0 arm64|rv64|arm64_apple|amd64_apple|amd64_win|i386|i386_regparm3|rv32|rv32i|rv32f|rv32d|csky|csky_fpu|mips_psp" >&2; exit 2 ;; esac
cxx=-lstdc++
skip() {   # (PATHB_CG_REQUIRE=1: that is a failure)
  echo "pathb-cg $arch: skipped ($1)"; [ "${PATHB_CG_REQUIRE:-0}" = 0 ]; exit
}
case "$(uname -sm) $arch" in
  "Darwin arm64 arm64_apple") cc=cc; run=; cxx=-lc++ ;;
  "Linux "*arm64_apple)
    cc="ruby tests/pathb-cg/apple-cc.rb"; run=qemu-aarch64; cxx="-lstdc++ -latomic"; [ "$(uname -m)" = aarch64 ] && run=
    command -v clang > /dev/null || skip "no clang" ;;
  "Darwin x86_64 amd64_apple") cc=cc; run=; cxx=-lc++ ;;
  "Linux "*amd64_apple)
    cc="ruby tests/pathb-cg/apple-cc.rb --x86_64"; run=qemu-x86_64 cxx="-lstdc++ -latomic"; [ "$(uname -m)" = x86_64 ] && run=
    command -v clang > /dev/null || skip "no clang" ;;
  "Linux x86_64 amd64_win")
    cc="ruby tests/pathb-cg/win-cc.rb"; run=tests/pathb-cg/win-run.sh
    for t in x86_64-w64-mingw32-gcc wineserver; do
      command -v $t > /dev/null || [ -x /usr/lib/wine/$t ] || skip "no $t"
    done ;;
  "Linux x86_64 i386"*)
    cc="ruby tests/pathb-cg/ia32-cc.rb"; run=
    [ "$arch" = i386 ] || export REGPARM=1 ;;
  "Linux "*" rv32"*)
    cc="ruby tests/pathb-cg/rv32-cc.rb"; export RV32_CC=${RV32_CC:-riscv32-none-elf-gcc} RV32_ARCH=rv32im RV32_ABI=ilp32
    run=${RV32_QEMU:-qemu-riscv32}; command -v $run > /dev/null || run=$run-static
    case $arch in
      rv32i) export RV32_ARCH=rv32i; run="$run -cpu rv32,m=false" ;;
      rv32f) export RV32_ARCH=rv32imafc RV32_ABI=ilp32f ;;
      rv32d) export RV32_ARCH=rv32imafdc RV32_ABI=ilp32d ;;
    esac
    command -v "${RV32_CC%% *}" > /dev/null || skip "no ${RV32_CC%% *}" ;;
  "Linux "*" csky"*)
    cc="ruby tests/pathb-cg/csky-cc.rb"; export CSKY_CC=${CSKY_CC:-csky-elf-gcc} CSKY_QEMU=${CSKY_QEMU:-qemu-cskyv2}
    # (its gcc has multiplications for ck803ef that qemu has not: the C is for a ck803)
    if [ "$arch" = csky ]; then run="$CSKY_QEMU -cpu ck803"; else cc="$cc -Wa,-mcpu=ck803ef"; run="$CSKY_QEMU -cpu ck803ef"; fi
    command -v "${CSKY_CC%% *}" > /dev/null || skip "no ${CSKY_CC%% *}" ;;
  "Linux x86_64 mips_psp")
    cc="ruby tests/pathb-cg/psp-cc.rb"; run=tests/pathb-cg/psp-run.sh; export PSP_CC=${PSP_CC:-psp-gcc} PSP_EMU=${PSP_EMU:-ppsspp-headless}
    command -v "${PSP_CC%% *}" > /dev/null && command -v "$PSP_EMU" > /dev/null || skip "no ${PSP_CC%% *} or $PSP_EMU" ;;
  "Linux $cpu $arch") cc=cc; run= ;;
  "Linux x86_64 $arch") cc="$cpu-linux-gnu-gcc -static"; run=qemu-$cpu ;;
  *) skip "needs Linux on $cpu or x86-64" ;;
esac
command -v ${cc%% *} > /dev/null && { [ -z "$run" ] || command -v ${run%% *} > /dev/null; } || skip "no ${cc%% *} or $run"
work=$(mktemp -d)
export WINEPREFIX=$work/wine
finish() {
  [ "$arch" != amd64_win ] || PATH=$PATH:/usr/lib/wine bash -c 'wineserver -k; :' > /dev/null 2>&1   # (Ubuntu's 9.0 aborts when it is done)
  rm -rf "$work"
}
trap finish EXIT
echo 'int main(void) { return 0; }' > "$work/m.c"; $cc "$work/m.c" $cxx -o "$work/m" 2> /dev/null || skip "${cc%% *} has no libstdc++, or no -m32"
case $arch in i386*) "$work/m" 2> /dev/null || skip "this system runs no 32-bit programs" ;; esac
if [ "$arch" = amd64_win ]; then mkdir "$WINEPREFIX"; $run "$work/m" > "$work/m.log" 2>&1 || skip "Wine runs no program: $(tail -n1 "$work/m.log")"; fi   # (it makes its prefix)
. tests/pathb-cg/ref.sh
tool=$(ruby scripts/pathb-cg.rb) || exit 1
cg="$tool -t $arch"
jobs=${JOBS:-$(nproc 2> /dev/null || sysctl -n hw.ncpu)}
command -v timeout > /dev/null || { timeout() { shift; "$@"; }; export -f timeout; }   # (macOS has none)
fail=0
result() { # NAME LOG: ok when the log has no line that starts with FAIL
  if grep -q '^FAIL' "$2"; then grep -A12 '^FAIL' "$2" | head -40; echo "FAIL $arch $1"; fail=1
  else echo "ok $arch $1: $(grep -c '^ok' "$2") pass"; fi
}
# riscv64 with -Y: the V extension, with registers of 16 bytes and longer ones
vector=
if [ "$arch" = rv64 ]; then
  if [ -n "$run" ]; then for n in 128 256; do vector="$vector$run -cpu rv64,v=true,vext_spec=v1.0,vlen=$n;"; done
  elif grep -q '^isa.*rv64[a-z]*v' /proc/cpuinfo; then vector="env;"
  else echo "skipped: loops of vectors (needs the V extension)"; fi
fi
# arm64 (Linux) with -V: Advanced SIMD, which every processor has
[ "$arch" != arm64 ] || vector="${run:-env};"
export arch cpu repo work cg cc cxx run vector

part() { # the text of a test between "# >>> NAME" and "# <<<"
  sed -n "/^# >>> $1/,/^# <<</p" "$2" | sed -e '1d;$d' -e 's/^# //' -e 's/#$//'
}
ssa() { # FILE [OPTIONS]
  local p=$work/s.$(basename "$1") st run=${3-$run}
  part driver "$1" > "$p.c"; part output "$1" > "$p.want"
  [ -s "$p.c" ] || echo > "$p.c"
  $cg $2 -o "$p.s" "$1" && $cc -w -o "$p" "$p.c" "$p.s" -lm || { echo "FAIL $1"; return; }
  timeout 60 $run "$p" a b c > "$p.out"; st=$?
  if [ -s "$p.want" ]; then diff "$p.out" "$p.want"; else [ $st = 0 ]; fi > "$p.diff" && echo "ok $1" || { echo "FAIL $1 (status $st)"; head -6 "$p.diff"; }
  rm -f "$p" "$p".*
}
# loops of vectors (loops.rb), against il-c.rb's scalar ones: most are vectorized
loops() {
  local p=$work/l$1 opt="-V -Y" kind= least=15 n r
  case $(($1 % 4)) in 0) opt="-V -Y -F" ;; 1) kind=exact ;; 2) kind=mixed least=10 ;; 3) kind=straight ;; esac
  # (arm64: no loads and stores of each second element or under a mask, and no vectors in straight code; what is counted
  # is the loops of the 40 that -R says are vectorized, as scalar floats are stored from the same registers)
  [ "$arch" != arm64 ] || { opt="$opt -R"; case $kind in mixed) least=8 ;; straight) least=0 ;; *) least=24 ;; esac; }
  ruby tests/pathb-cg/loops.rb "$1" 40 $kind > "$p.il" && reference "$p" "$arch" && $cg $opt -o "$p.x.s" "$p.il" 2> "$p.report" || { echo "FAIL seed $1"; return; }
  if [ -n "$as" ]; then "$as" --arch=${cpu/aarch64/arm64} -o "$p.o" "$p.x.s"; else $cc -c -o "$p.o" "$p.x.s"; fi && $cc -o "$p.x" "$p.o" || { echo "FAIL seed $1: the assembler"; return; }
  if [ "$arch" = arm64 ]; then n=$(grep -c 'loop vectorized' "$p.report"); else n=$(grep -c '	vse\|	vsse\|	vslidedown' "$p.x.s"); fi
  while read -r -d ';' r; do
    timeout 60 $r "$p.x" > "$p.xo" 2> /dev/null < /dev/null; echo "status $?" >> "$p.xo"
    if ! cmp -s "$p.ro" "$p.xo"; then echo "FAIL seed $1: $r"; diff "$p.ro" "$p.xo" | head -6; return; fi
  done <<< "$vector"
  if [ "$n" -lt "$least" ]; then echo "FAIL seed $1: only $n vector stores and sums"; else echo "ok seed $1"; fi
  rm -f "$p".*
}
# The same loops with -V -Yd: a loop tests __pathb_rvv before its vectors. With the flag 0 (the object's own, weak) on a processor
# without the V extension, and with a strong 1 on those with it; no instruction of the extension is outside the loops.
dloops() {
  local p=$work/d$1 opt="-V -Yd" kind= n r
  case $(($1 % 4)) in 0) opt="-V -Yd -F" ;; 1) kind=exact ;; 2) kind=mixed ;; 3) kind=straight ;; esac
  ruby tests/pathb-cg/loops.rb "$1" 40 $kind > "$p.il" && reference "$p" "$arch" && $cg $opt -o "$p.x.s" "$p.il" || { echo "FAIL seed $1"; return; }
  if [ -n "$as" ]; then "$as" --arch=riscv64 -o "$p.o" "$p.x.s"; else $cc -c -o "$p.o" "$p.x.s"; fi && $cc -o "$p.x" "$p.o" && $cc -o "$p.y" "$p.o" "$work/rvv1.o" ||
    { echo "FAIL seed $1: the assembler"; return; }
  [ "$kind" = straight ] || grep -q '__pathb_rvv' "$p.x.s" || { echo "FAIL seed $1: no loop tests __pathb_rvv"; return; }
  timeout 60 $plain "$p.x" > "$p.xo" 2> /dev/null < /dev/null; echo "status $?" >> "$p.xo"
  if ! cmp -s "$p.ro" "$p.xo"; then echo "FAIL seed $1: the flag 0, without the extension"; diff "$p.ro" "$p.xo" | head -6; return; fi
  while read -r -d ';' r; do
    timeout 60 $r "$p.y" > "$p.xo" 2> /dev/null < /dev/null; echo "status $?" >> "$p.xo"
    if ! cmp -s "$p.ro" "$p.xo"; then echo "FAIL seed $1: the flag 1, $r"; diff "$p.ro" "$p.xo" | head -6; return; fi
  done <<< "$vector"
  echo "ok seed $1"
  rm -f "$p".*
}
fuzz() {
  local p=$work/f$1 opt st
  case $(($1 % 8)) in 1) opt="-G strong" ;; 3) opt="-G all" ;; 5) opt=-n ;; 7) opt=-F ;; *) opt= ;; esac
  ruby tests/pathb-cg/fuzz.rb "$1" 8 "$p" "$arch" || { echo "FAIL seed $1"; return; }
  $cg $opt -o "$p.x.s" "$p.il" &&
    reference "$p" "$arch" && $cc -w -o "$p.x" "$p.c" "$p.x.s" $cxx || { echo "FAIL seed $1"; return; }
  timeout 60 $run "$p.x" > "$p.xo" 2> /dev/null; st=$?
  [ "$arch $st" != "amd64_win 3" ] || st=134   # (abort()'s status there, of a program that catches no exception)
  echo "status $st" >> "$p.xo"
  if cmp -s "$p.ro" "$p.xo"; then echo "ok seed $1"; else echo "FAIL seed $1"; diff "$p.ro" "$p.xo" | head -6; fi
  rm -f "$p".*
}
abi() {
  local p=$work/a$1
  ruby tests/pathb-cg/abi.rb "$1" 10 "$p" "$arch" && $cg -o "$p.1.s" "$p.il" && $cg -o "$p.2.s" "$p.2.il" && $cc -O1 -w -o "$p" "$p.c" "$p.1.s" "$p.2.s" &&
    timeout 60 $run "$p" > "$p.o" && echo "ok seed $1" || { echo "FAIL seed $1"; head -5 "$p.o"; }
  rm -f "$p" "$p".*
}
export -f part ssa loops dloops fuzz abi

case $arch in csky*)
  { echo "#!/bin/sh"; echo "exec $tool \"\$@\""; } > "$work/cg"; chmod +x "$work/cg"
  bin=$work/cg CSKY_CC="$CSKY_CC -mcpu=ck803" timeout 300 sh tests/il/tools/test-csky.sh > "$work/own" 2>&1 < /dev/null
  sed -n -e 's/^\(.*[^ ]\)  *\[ok\]$/ok \1/p' -e '/\[skip\]$/d' -e 's/^\(.*[^ ]\)  *\[.*\]$/FAIL \1/p' "$work/own" > "$work/ssa"
  grep -q '^ok' "$work/ssa" || { echo "FAIL"; tail -5 "$work/own"; } >> "$work/ssa"
  result "tests/il" "$work/ssa" ;;
mips_psp | rv32*)   # (those of tests/il that take no 64-bit address, as tools/test-csky.sh has them)
  top="abi7 cmp1 copy cup double eucl flagsink fold1 fpcnv gvn1 gvn2 isel1 isel2 isel3 ivsr-down ivsr-giveup ivsr-outside ivsr-wadd jthread-and ldhoist loadfwd-const loop mandel max philv prime rega1 rotate spill1 vec-slp"
  # (csky/abi.ssa is of csky's layouts; eh.ssa has a driver in C++, below)
  emu='/csky/\(abi\|eh\)\.ssa'
  # (a gcc that emulates TLS, as xPack's does, cannot compile tls.ssa's C: its thread-locals are not the ones of pathb-cg's code)
  case $arch in rv32*) echo '__thread int x; int *f(void) { return &x; }' | $RV32_CC -march=$RV32_ARCH -mabi=$RV32_ABI -x c -S -o - - | grep -q emutls && emu='/csky/\(abi\|eh\|tls\)\.ssa' ;; esac
  { ls "$repo"/tests/il/csky/*.ssa $([ "$arch" = mips_psp ] && echo "$repo/tests/pathb-cg/psp/*.ssa") 2> /dev/null | grep -v "$emu"; for n in abi extern long mem ops; do echo "$repo/tests/il/i386/$n.ssa"; done
    for n in $top; do echo "$repo/tests/il/$n.ssa"; done; } |
    xargs grep -LE "^# skip.* $arch( |\$)" | xargs -P "$jobs" -I{} bash -c 'ssa "$1" > "$(mktemp "$work/ssa.XXXXXX")" 2>&1' _ {}
  cat "$work"/ssa.* > "$work/ssa"; result "tests/il" "$work/ssa" ;;
i386*)   # (tests/il's of it have a runner of their own, for both conventions)
  { echo "#!/bin/sh"; echo "exec $tool \"\$@\""; } > "$work/cg"; chmod +x "$work/cg"
  bin=$work/cg timeout 300 sh tests/il/tools/test-i386.sh > "$work/own" 2>&1 < /dev/null
  sed -n -e 's/^\(.*[^ ]\)  *\[ok\]$/ok \1/p' -e 's/^\(.*[^ ]\)  *\[.*\]$/FAIL \1/p' "$work/own" > "$work/ssa"
  grep -q '^ok' "$work/ssa" || { echo "FAIL"; tail -5 "$work/own"; } >> "$work/ssa"
  result "tests/il" "$work/ssa" ;;
*)
# (what has x86's registers; win-cc.rb has no pthreads; apple-cc.rb has no sigaction)
skip='callee-saved'; case $arch in amd64_win) skip="$skip|atomic_index|cmpxchg" ;; esac; case $cc in *apple-cc*) skip="$skip|conaddr" ;; esac
ls "$repo"/tests/il/[!_]*.ssa "$repo"/tests/pathb-cg/cases/*.ssa | grep -Ev "/($skip)\.ssa\$" |
  xargs grep -LE "^# skip.* $arch( |\$)" | xargs -P "$jobs" -I{} bash -c 'ssa "$1" > "$(mktemp "$work/ssa.XXXXXX")" 2>&1' _ {}
cat "$work"/ssa.* > "$work/ssa"; result "tests/il and cases/" "$work/ssa" ;;
esac
from=${PATHB_CG_SEED:-1} n=${PATHB_CG_FUZZ:-200}
if [ -n "$vector" ]; then
  as=$(ruby scripts/qbe-as.rb) || as=
  export as
  ls "$repo"/tests/il/vec-*.ssa "$repo"/tests/il/{loop,sum,prime,mem1,mem2,mem3}.ssa "$repo"/tests/pathb-cg/cases/vec-*.ssa | xargs grep -LE "^# skip.* $arch( |\$)" |
    xargs -P "$jobs" -I{} bash -c 'ssa "$1" "-V -Y -F" "${vector%%;*}" > "$(mktemp "$work/vec.XXXXXX")" 2>&1' _ {}
  cat "$work"/vec.* > "$work/vec"; result "tests/il's loops, vectorized" "$work/vec"
  seq "$from" $((from + n / 5 - 1)) | xargs -P "$jobs" -I{} bash -c 'loops "$1" > "$work/loops.$1" 2>&1' _ {}
  cat "$work"/loops.* > "$work/loops"; result "random loops" "$work/loops"
  # (qemu's rv64 without v: an instruction of the extension outside the test is an illegal one there; on a real machine, the machine)
  if [ "$arch" = rv64 ]; then
  plain=${run:+$run -cpu rv64,v=false}; export plain
  echo 'int __pathb_rvv = 1;' > "$work/rvv1.c" && $cc -c -o "$work/rvv1.o" "$work/rvv1.c"
  seq "$from" $((from + n / 5 - 1)) | xargs -P "$jobs" -I{} bash -c 'dloops "$1" > "$work/dloops.$1" 2>&1' _ {}
  cat "$work"/dloops.* > "$work/dloops"; result "random loops with -Yd" "$work/dloops"
  fi
fi
seq "$from" $((from + n - 1)) | xargs -P "$jobs" -I{} bash -c 'fuzz "$1" > "$work/fuzz.$1" 2>&1' _ {}
cat "$work"/fuzz.* > "$work/fuzz"; result "random functions" "$work/fuzz"
seq "$from" $((from + n / 2 - 1)) | xargs -P "$jobs" -I{} bash -c 'abi "$1" > "$work/abi.$1" 2>&1' _ {}
cat "$work"/abi.* > "$work/abi"; result "random signatures" "$work/abi"

{
  # a table of jumps, which QBE has for x86-64 only
  printf 'function w $f(w %%x) {\n@s\n\tjtab %%x, @d, @a, @b, @c, @a, @b\n@a\n\tret 10\n@b\n\tret 20\n@c\n\tret 30\n@d\n\tret 40\n}\n' > "$work/jt.il"
  printf 'export function w $main() {\n@s\n\t%%a =w call $f(w 0)\n\t%%b =w call $f(w 2)\n\t%%c =w call $f(w 4)\n\t%%d =w call $f(w -1)\n\t%%e =w mul %%b, 2\n\t%%x =w add %%a, %%e\n\t%%g =w mul %%c, 3\n\t%%y =w add %%x, %%g\n\t%%h =w mul %%d, 4\n\t%%z =w add %%y, %%h\n\t%%r =w cnew %%z, 290\n\tret %%r\n}\n' >> "$work/jt.il"
  $cg -o "$work/jt.s" "$work/jt.il" && grep -q '^[.]*[lL]xjt' "$work/jt.s" && $cc -o "$work/jt" "$work/jt.s" && $run "$work/jt" && echo "ok jtab" || echo "FAIL jtab"
  # the stack guard stops a function whose array overflows
  printf 'export function w $smash(l %%n) {\n@s\n\t%%a =l alloc8 24\n@l\n\t%%i =l phi @s 0, @l %%j\n\t%%p =l add %%a, %%i\n\tstoreb 65, %%p\n\t%%j =l add %%i, 1\n\t%%c =w cultl %%j, %%n\n\tjnz %%c, @l, @e\n@e\n\t%%r =w loadub %%a\n\tret %%r\n}\n' > "$work/g.il"
  printf '#include <stdlib.h>\nint smash(long);\nint main(int c, char **v) { return smash(atoi(v[1])) != 65; }\n' > "$work/g.c"
  [ "$arch" = arm64_apple ] || [ "$cpu" = x86_64 ] || [ "$cpu" = csky ] || [ "$cpu" = riscv32 ] || [ "$arch" = mips_psp ] || for o in "-G strong" "-G all"; do   # (as QBE: none for Mach-O, PE, i386 and csky)
    $cg $o -o "$work/g.s" "$work/g.il" && $cc -o "$work/g" "$work/g.c" "$work/g.s" && $run "$work/g" 24 && ($run "$work/g" 32) 2>&1 | grep -q smashing && echo "ok $o" || echo "FAIL $o"
  done
  # values that change places, in slots near and far, and as many arguments (swap.rb)
  case $arch in i386* | csky* | mips* | rv32*) ptr=w ;; *) ptr=l ;; esac
  for n in 24 300; do
    ruby tests/pathb-cg/swap.rb $n $ptr > "$work/swap.il"
    for o in -n ""; do $cg $o -o "$work/swap.s" "$work/swap.il" && $cc -o "$work/swap" "$work/swap.s" && $run "$work/swap" && echo "ok swap $n $o" || echo "FAIL swap $n $o"; done
  done
  if [ "$arch" = mips_psp ]; then   # exceptions of psp-g++'s code, caught and passed on by landing pads
    $cg -o "$work/eh.s" tests/il/csky/eh.ssa && $cc -w -Os -o "$work/eh" tests/il/tools/csky/eh-driver.cpp "$work/eh.s" && $run "$work/eh" > "$work/eh.out" &&
      cmp -s "$work/eh.out" tests/il/tools/csky/eh.out && echo "ok landing pads of C++" || echo "FAIL landing pads of C++"
    # what keeps its code small is done (psp/small.ssa): conditional moves, and one call where three ways end alike
    $cg -o "$work/small.s" tests/pathb-cg/psp/small.ssa && [ "$(grep -c '	jal	ext3' "$work/small.s")" = 3 ] && [ "$(grep -c '	mov[nz]	' "$work/small.s")" -ge 4 ] &&
      echo "ok conditional moves and merged blocks" || echo "FAIL conditional moves and merged blocks"
  fi
  case $arch in i386* | csky* | mips* | rv32*) ;; *)   # forms of the exception tables that the emitter does not write (macOS: without the pad of C's personality; a name in quotes is one of the assembler)
    if [ "${arch%_apple}" = "$arch" ]; then cp tests/pathb-cg/pads.il "$work/pads.il"; cp tests/pathb-cg/pads.cpp "$work/pads.cpp"; cp tests/pathb-cg/pads.out "$work/pads.want"
    else sed -e '/^# cproc/,$d' -e 's/$"_/$"__/' tests/pathb-cg/pads.il > "$work/pads.il"; sed '/old(0)/,/shared(4)/d' tests/pathb-cg/pads.cpp > "$work/pads.cpp"; head -n1 tests/pathb-cg/pads.out > "$work/pads.want"; fi
    for o in "" -U; do
      $cg $o -o "$work/pads.s" "$work/pads.il" && $cc -w -o "$work/pads" "$work/pads.cpp" "$work/pads.s" $cxx && $run "$work/pads" > "$work/pads.o"
      diff "$work/pads.o" "$work/pads.want" && echo "ok pads $o" || echo "FAIL pads $o"
    done ;;
  esac
} > "$work/more" 2>&1; result "jump tables, the stack guard, exchanges and landing pads" "$work/more"
case $arch in rv32*) if [ -x build/pathb/cmake/bin/cpfe ]; then
  # nfcc and nfcxx --target=$arch: C and C++ whose output has to be that of the toolchain's own build
  : > "$work/drv"
  tc=${RV32_CC%gcc}
  ${tc}gcc -march=$RV32_ARCH -mabi=$RV32_ABI -O1 -c tests/pathb-cg/rv32-tp.c -o "$work/tp.o"
  for f in tests/pathb-cg/rv32/*.c tests/pathb-cg/rv32/*.cpp; do
    case $f in *.c) ref="${tc}gcc -std=gnu11"; ours=./nfcc ;; *) ref="${tc}g++ -std=gnu++17"; ours=./nfcxx ;; esac
    p=$work/drv.$(basename "$f" | tr . -)
    : > "$p.log"
    out=${f%.*}.out   # (what the program prints, where the toolchain cannot build it)
    if [ -f "$out" ]; then cp "$out" "$p.want"
    else $ref -march=${RV32_ARCH}_zicsr_zifencei -mabi=$RV32_ABI -O2 -static "$f" "$work/tp.o" -o "$p.ref" -lm && timeout 60 $run "$p.ref" > "$p.want" || { echo "FAIL $f: the reference"; continue; } >> "$work/drv"; fi
    # as it is, by link-time optimization, and with tools/qbe-as as the assembler
    for way in "" -flto qbe-as; do
      rm -f "$p" "$p.got"
      case $way in qbe-as) as=qbe-as opt= ;; *) as= opt=$way ;; esac
      if RV32_PREFIX=$tc NFCXX_PATHB_AS=$as $ours --target=$arch -mabi=$RV32_ABI -march=$RV32_ARCH -O2 $opt "$f" "$work/tp.o" -o "$p" -lm > "$p.log" 2>&1 &&
        timeout 60 $run "$p" > "$p.got" && cmp -s "$p.want" "$p.got"; then echo "ok $f $way"
      else echo "FAIL $f $way"; head -5 "$p.log"; diff "$p.want" "$p.got" | head -5; fi >> "$work/drv"
    done
  done
  result "nfcc and nfcxx" "$work/drv"
fi ;; esac
case $arch in *_apple | arm64 | rv64) if [ -x build/pathb/cmake/bin/cpfe ]; then
  # the emitter's part of the calling convention, against clang; and what the driver adds to a unit
  drv() { # own NAME [C FILE]
    local d=$work/$1; mkdir -p "$d"
    PATHB_QBE_TARGET=$arch PATHB_KEEP=$d scripts/pathb-cc.rb -O2 -c -o "$d/$2.o" tests/pathb-cg/apple/$2.cpp > "$d/log" 2>&1
    [ -s "$d/$2.s" ] && $cc -O1 -w -o "$d/$2" ${3-} "$d/$2.s" $cxx && $run "$d/$2" > "$d/out" && echo "ok $*" || { echo "FAIL $*"; tail -n3 "$d/log" "$d/out"; }
  }
  has() { grep -q "$2" "$work/$1/unit.s" && echo "ok $1 has $2" || echo "FAIL $1 has no $2"; }
  hasnt() { grep "$2" "$work/$1/unit.s" | sed "s/^/FAIL $1: /" | grep . || echo "ok $1 has no $2"; }
  case $arch in arm64 | rv64) cxx="$cxx -latomic" ;; esac
  { case $arch in *_apple) drv own abi tests/pathb-cg/apple/abi.c ;; esac
    drv own unit; hasnt own "__atomic_\(load\|store\|fetch_add\|compare\)"; has own '^[.]*[lL]xjt'
    case $arch in amd64*) ;; *) has own "__pathb_fence:" ;; esac
    # (--avx2 is the V extension here; arm64's vectors are in the rounds above, not asked of the driver)
    if [ -n "$vector" ] && [ "$arch" = rv64 ]; then
      printf 'extern "C" int printf(const char *, ...);\nint a[99], b[99];\n__attribute__((noinline)) void f(int *a, int *b, int n) { for (int i = 0; i < n; i++) a[i] += b[i] * 3; }\nint main() { int s = 0; for (int i = 0; i < 99; i++) a[i] = i, b[i] = i * i; f(a, b, 99); for (int i = 0; i < 99; i++) s += a[i]; printf("%%d\\n", s); }\n' > "$work/v.cpp"
      PATHB_QBE_TARGET=$arch scripts/pathb-cc.rb --vectorize --avx2 --keep="$work/v" -c "$work/v.cpp" -o "$work/v.o" && grep -q '	vmul.vv' "$work"/v/*.s &&
        $cc "$work/v.o" -o "$work/vx" && [ "$(${vector%%;*} "$work/vx")" = 960498 ] && echo "ok --avx2" || echo "FAIL --avx2"
    fi } > "$work/drv" 2>&1; result "the driver's calls" "$work/drv"
fi ;; esac
exit $fail
