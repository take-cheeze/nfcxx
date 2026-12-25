#!/bin/bash
# tools/pathb-cg for arm64 and riscv64 Linux: QBE's tests and those in cases/, random functions (fuzz.rb) whose results have to be those
# of QBE's code for the target, random signatures (abi.rb) whose callers and callees are the C compiler's too, jump tables, and the
# stack guard. On that machine, or on x86-64 with its cross compiler (aarch64-linux-gnu-gcc, riscv64-linux-gnu-gcc) and qemu.
# arm64_apple is macOS on arm64: there, or on Linux as arm64 is, with clang besides (apple-cc.rb).
# amd64_win is Windows: on x86-64 Linux with MinGW-w64's gcc (win-cc.rb) and Wine (win-run.sh).
# i386 and i386_regparm3 are 32-bit x86: on x86-64 Linux with gcc -m32, which needs no 32-bit C library (ia32-cc.rb).
# csky and csky_fpu are C-SKY's CK803: on Linux with CSKY_CC, a csky-elf-gcc, and CSKY_QEMU, XuanTie's qemu-cskyv2 (csky-cc.rb).
# mips_psp is the PSP's Allegrex: on x86-64 Linux with PSP_CC, pspdev's psp-gcc (psp-cc.rb), and PSP_EMU, PPSSPP's ppsspp-headless (psp-run.sh).
# QBE has no such target: the random functions' results have to be those of the same functions with addresses of class l on this machine.
#   tests/pathb-cg/cross.sh arm64|rv64|arm64_apple|amd64_win|i386|i386_regparm3|csky|csky_fpu|mips_psp   (PATHB_CG_FUZZ: random programs of 8 functions, default 200; PATHB_CG_SEED; JOBS)
cd "$(dirname "$0")/../.." || exit 1
repo=$PWD
arch=${1:-arm64}
case $arch in arm64) cpu=aarch64 ;; rv64) cpu=riscv64 ;; arm64_apple) cpu=aarch64 ;; amd64_win | i386 | i386_regparm3) cpu=x86_64 ;; csky*) cpu=csky ;; mips_psp) cpu=x86_64 ;; *) echo "usage: $0 arm64|rv64|arm64_apple|amd64_win|i386|i386_regparm3|csky|csky_fpu|mips_psp" >&2; exit 2 ;; esac
cxx=-lstdc++
skip() {   # (PATHB_CG_REQUIRE=1: that is a failure)
  echo "pathb-cg $arch: skipped ($1)"; [ "${PATHB_CG_REQUIRE:-0}" = 0 ]; exit
}
case "$(uname -sm) $arch" in
  "Darwin arm64 arm64_apple") cc=cc; run=; cxx=-lc++ ;;
  "Linux "*arm64_apple)
    cc="ruby tests/pathb-cg/apple-cc.rb"; run=qemu-aarch64; [ "$(uname -m)" = aarch64 ] && run=
    command -v clang > /dev/null || skip "no clang" ;;
  "Linux x86_64 amd64_win")
    cc="ruby tests/pathb-cg/win-cc.rb"; run=tests/pathb-cg/win-run.sh
    for t in x86_64-w64-mingw32-gcc wineserver; do
      command -v $t > /dev/null || [ -x /usr/lib/wine/$t ] || skip "no $t"
    done ;;
  "Linux x86_64 i386"*)
    cc="ruby tests/pathb-cg/ia32-cc.rb"; run=
    [ "$arch" = i386 ] || export REGPARM=1 ;;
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
[ -x build/qbe/qbe ] || skip "needs scripts/setup-qbe.sh"
cg="$(ruby scripts/pathb-cg.rb) -t $arch --qbe=$repo/build/qbe/qbe" || exit 1
qbe="$repo/build/qbe/qbe -t $arch"
jobs=${JOBS:-$(nproc 2> /dev/null || sysctl -n hw.ncpu)}
command -v timeout > /dev/null || { timeout() { shift; "$@"; }; export -f timeout; }   # (macOS has none)
fail=0
result() { # NAME LOG: ok when the log has no line that starts with FAIL
  if grep -q '^FAIL' "$2"; then grep -A12 '^FAIL' "$2" | head -40; echo "FAIL $arch $1"; fail=1
  else echo "ok $arch $1: $(grep -c '^ok' "$2") pass$(grep -c '^none' "$2" | sed -n 's/^[1-9].*/, & that QBE cannot compile/p')"; fi
}
export arch repo work cg qbe cc cxx run NFCXX_PATHB_CG=strict

part() { # the text of a test between "# >>> NAME" and "# <<<"
  sed -n "/^# >>> $1/,/^# <<</p" "$2" | sed -e '1d;$d' -e 's/^# //' -e 's/#$//'
}
ssa() {
  local p=$work/s.$(basename "$1") st
  part driver "$1" > "$p.c"; part output "$1" > "$p.want"
  [ -s "$p.c" ] || echo > "$p.c"
  $cg -o "$p.s" "$1" && $cc -w -o "$p" "$p.c" "$p.s" -lm || { echo "FAIL $1"; return; }
  timeout 60 $run "$p" a b c > "$p.out"; st=$?
  if [ -s "$p.want" ]; then diff "$p.out" "$p.want"; else [ $st = 0 ]; fi > "$p.diff" && echo "ok $1" || { echo "FAIL $1 (status $st)"; head -6 "$p.diff"; }
  rm -f "$p" "$p".*
}
fuzz() {
  local p=$work/f$1 opt
  case $(($1 % 8)) in 1) opt="-G strong" ;; 3) opt="-G all" ;; 5) opt=-n ;; 7) opt=-F ;; *) opt= ;; esac
  ruby tests/pathb-cg/fuzz.rb "$1" 8 "$p" "$arch" || { echo "FAIL seed $1"; return; }
  if [ "$arch" = mips_psp ]; then   # (the reference is this machine's code for PREFIX.ref.il)
    $cg -o "$p.x.s" "$p.il" && $cc -w -o "$p.x" "$p.c" "$p.x.s" &&
      NFCXX_PATHB_CG= ${cg%% *} --qbe="$repo/build/qbe/qbe" -o "$p.q.s" "$p.ref.il" && cc -w -o "$p.q" "$p.c" "$p.q.s" -lm || { echo "FAIL seed $1"; return; }
    timeout 60 "$p.q" > "$p.qo"; echo "status $?" >> "$p.qo"
    timeout 60 $run "$p.x" > "$p.xo"; echo "status $?" >> "$p.xo"
    if cmp -s "$p.qo" "$p.xo"; then echo "ok seed $1"; else echo "FAIL seed $1"; diff "$p.qo" "$p.xo" | head -6; fi
    rm -f "$p".*
    return
  fi
  if ! { $qbe -o "$p.q.s" "$p.il"; } 2> "$p.err"; then   # (rv64's emitter: no moves between spill slots, or of a constant to one, ...)
    if grep -q "\(rv64\|csky\)/emit.c:.*\(dying\|failed\)" "$p.err"; then echo "none seed $1"; else echo "FAIL seed $1"; cat "$p.err"; fi
    rm -f "$p".*
    return
  fi
  $cg $opt -o "$p.x.s" "$p.il" &&
    $cc -w -o "$p.q" "$p.c" "$p.q.s" $cxx && $cc -w -o "$p.x" "$p.c" "$p.x.s" $cxx || { echo "FAIL seed $1"; return; }
  timeout 60 $run "$p.q" > "$p.qo"; echo "status $?" >> "$p.qo"
  timeout 60 $run "$p.x" > "$p.xo"; echo "status $?" >> "$p.xo"
  if cmp -s "$p.qo" "$p.xo"; then echo "ok seed $1"; else echo "FAIL seed $1"; diff "$p.qo" "$p.xo" | head -6; fi
  rm -f "$p".*
}
# (without QBE, which has a few of the rare cases wrong: arm64's va_start behind an aggregate that is too large for the registers left,
# rv64's floats in aggregates that take the last registers)
abi() {
  local p=$work/a$1
  ruby tests/pathb-cg/abi.rb "$1" 10 "$p" "$arch" && $cg -o "$p.1.s" "$p.il" && $cg -o "$p.2.s" "$p.2.il" && $cc -O1 -w -o "$p" "$p.c" "$p.1.s" "$p.2.s" &&
    timeout 60 $run "$p" > "$p.o" && echo "ok seed $1" || { echo "FAIL seed $1"; head -5 "$p.o"; }
  rm -f "$p" "$p".*
}
export -f part ssa fuzz abi

case $arch in csky*)
  { echo "#!/bin/sh"; echo "exec ${cg% -t * --qbe=*} --qbe=$repo/build/qbe/qbe \"\$@\""; } > "$work/cg"; chmod +x "$work/cg"
  bin=$work/cg CSKY_CC="$CSKY_CC -mcpu=ck803" timeout 300 sh 3rd/qbe/tools/test-csky.sh > "$work/own" 2>&1 < /dev/null
  sed -n -e 's/^\(.*[^ ]\)  *\[ok\]$/ok \1/p' -e '/\[skip\]$/d' -e 's/^\(.*[^ ]\)  *\[.*\]$/FAIL \1/p' "$work/own" > "$work/ssa"
  grep -q '^ok' "$work/ssa" || { echo "FAIL"; tail -5 "$work/own"; } >> "$work/ssa"
  result "QBE's tests" "$work/ssa" ;;
mips_psp)   # (those of QBE's tests that take no 64-bit address, as tools/test-csky.sh has them)
  top="abi7 cmp1 copy cup double eucl flagsink fold1 fpcnv gvn1 gvn2 isel1 isel2 isel3 ivsr-down ivsr-giveup ivsr-outside ivsr-wadd jthread-and ldhoist loadfwd-const loop mandel max philv prime rega1 rotate spill1 vec-slp"
  # (csky/abi.ssa is of csky's layouts; eh.ssa has a driver in C++, below)
  { ls "$repo"/3rd/qbe/test/csky/*.ssa "$repo"/tests/pathb-cg/psp/*.ssa 2> /dev/null | grep -v '/csky/\(abi\|eh\).ssa'; for n in abi extern long mem ops; do echo "$repo/3rd/qbe/test/i386/$n.ssa"; done
    for n in $top; do echo "$repo/3rd/qbe/test/$n.ssa"; done; } |
    xargs grep -LE "^# skip.* $arch( |\$)" | xargs -P "$jobs" -I{} bash -c 'ssa "$1" > "$(mktemp "$work/ssa.XXXXXX")" 2>&1' _ {}
  cat "$work"/ssa.* > "$work/ssa"; result "QBE's tests" "$work/ssa" ;;
i386*)   # (QBE's tests of it have a runner of their own, for both conventions)
  { echo "#!/bin/sh"; echo "exec ${cg% -t * --qbe=*} --qbe=$repo/build/qbe/qbe \"\$@\""; } > "$work/cg"; chmod +x "$work/cg"
  bin=$work/cg timeout 300 sh 3rd/qbe/tools/test-i386.sh > "$work/own" 2>&1 < /dev/null
  sed -n -e 's/^\(.*[^ ]\)  *\[ok\]$/ok \1/p' -e 's/^\(.*[^ ]\)  *\[.*\]$/FAIL \1/p' "$work/own" > "$work/ssa"
  grep -q '^ok' "$work/ssa" || { echo "FAIL"; tail -5 "$work/own"; } >> "$work/ssa"
  result "QBE's tests" "$work/ssa" ;;
*)
# (what has x86's atomic instructions or registers; apple-cc.rb has no sigaction)
skip=; case $cc in *apple-cc*) skip='|conaddr' ;; esac
ls "$repo"/3rd/qbe/test/[!_]*.ssa "$repo"/tests/pathb-cg/cases/*.ssa | grep -Ev "/(atomic_index|cmpxchg|callee-saved$skip)\.ssa\$" |
  xargs grep -LE "^# skip.* $arch( |\$)" | xargs -P "$jobs" -I{} bash -c 'ssa "$1" > "$(mktemp "$work/ssa.XXXXXX")" 2>&1' _ {}
cat "$work"/ssa.* > "$work/ssa"; result "QBE's tests and cases/" "$work/ssa" ;;
esac
from=${PATHB_CG_SEED:-1} n=${PATHB_CG_FUZZ:-200}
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
  [ "$arch" = arm64_apple ] || [ "$cpu" = x86_64 ] || [ "$cpu" = csky ] || [ "$arch" = mips_psp ] || for o in "-G strong" "-G all"; do   # (as QBE: none for Mach-O, PE, i386 and csky)
    $cg $o -o "$work/g.s" "$work/g.il" && $cc -o "$work/g" "$work/g.c" "$work/g.s" && $run "$work/g" 24 && ($run "$work/g" 32) 2>&1 | grep -q smashing && echo "ok $o" || echo "FAIL $o"
  done
  if [ "$arch" = mips_psp ]; then   # exceptions of psp-g++'s code, caught and passed on by landing pads
    $cg -o "$work/eh.s" 3rd/qbe/test/csky/eh.ssa && $cc -w -Os -o "$work/eh" 3rd/qbe/tools/csky/eh-driver.cpp "$work/eh.s" && $run "$work/eh" > "$work/eh.out" &&
      cmp -s "$work/eh.out" 3rd/qbe/tools/csky/eh.out && echo "ok landing pads" || echo "FAIL landing pads"
  fi
} > "$work/more" 2>&1; result "jump tables and the stack guard" "$work/more"
if [ "$arch" = arm64_apple ] && [ -x build/pathb/cmake/bin/cpfe ]; then
  # the emitter's part of the calling convention, against clang
  for c in own qbe; do
    d=$work/$c; mkdir -p "$d"
    NFCXX_PATHB_CODEGEN=$c PATHB_QBE_TARGET=$arch PATHB_KEEP=$d scripts/pathb-cc.rb -O2 -c -o "$d/abi.o" tests/pathb-cg/apple/abi.cpp > "$d/log" 2>&1
    [ -s "$d/abi.s" ] && $cc -O1 -w -o "$d/abi" tests/pathb-cg/apple/abi.c "$d/abi.s" && $run "$d/abi" > "$d/out" && echo "ok $c" || { echo "FAIL $c"; tail -3 "$d/log" "$d/out"; }
  done > "$work/drv" 2>&1; result "the driver's calls" "$work/drv"
fi
exit $fail
