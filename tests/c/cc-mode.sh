#!/usr/bin/env bash
# nfcc (the drop-in cc wrapper): invoke it the way make, rake and autoconf do, on both backends.
#   NFCXX_BACKEND=gcc|qbe   (default: both)
cd "$(dirname "$0")/../.."
root=$PWD; nfcc=$root/nfcc
backends=${NFCXX_BACKEND:-"gcc"}
if [ -z "${NFCXX_BACKEND:-}" ] && [ "$(uname -s)" = Linux ]; then
  case $(uname -m) in x86_64|aarch64|arm64) backends="gcc pathb" ;; esac   # Path B is the default on Linux x86-64 and arm64
fi
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
pass=0; fail=0
ok() { echo "ok   $b $1"; pass=$((pass + 1)); }
bad() { echo "FAIL $b $1: $2"; fail=$((fail + 1)); }
# check NAME CMD...: CMD succeeds
check() { local n=$1; shift; if out=$("$@" 2>&1); then ok "$n"; else bad "$n" "$(head -3 <<<"$out" | tr '\n' ' ')"; fi; }
# rejects NAME EXPECTED-TEXT ARGS...: nfcc exits non-zero, says nfcc: error: ... EXPECTED-TEXT, writes no output file
rejects() {
  local n=$1 want=$2; shift 2
  rm -f "$w/rej.o"
  if out=$("$nfcc" "$@" 2>&1); then bad "reject $n" "was accepted"
  elif ! grep -q "^nfcc: error: .*$want" <<<"$out"; then bad "reject $n" "message was: $(head -2 <<<"$out" | tr '\n' ' ')"
  elif [ -e "$w/rej.o" ]; then bad "reject $n" "wrote output anyway"
  else ok "reject $n"; fi
}

for b in $backends; do
  export NFCXX_BACKEND=$b
  w=$tmp/$b; mkdir -p "$w/inc" "$w/sys" "$w/lib" && cd "$w" || exit 1

  cat > inc/cfg.h <<'EOF'
#define CFG_VALUE 30
EOF
  cat > sys/sysh.h <<'EOF'
#define SYS_VALUE 5
EOF
  cat > pre.h <<'EOF'
#define PRE_VALUE 7
EOF
  cat > main.c <<'EOF'
#include <stdio.h>
#include "util.h"
#include <cfg.h>
#include <sysh.h>
int main(void) {
  printf("%d\n", util_add(CFG_VALUE, SYS_VALUE) + PRE_VALUE + EXTRA);   /* 36+7+100 */
  return util_add(CFG_VALUE, SYS_VALUE) + PRE_VALUE + EXTRA- 142;        /* 143 - 142 */
}
EOF
  cat > util.h <<'EOF'
int util_add(int, int);
EOF
  cat > util.c <<'EOF'
#include "util.h"
int util_add(int a, int b) { return a + b + 1; }
EOF

  # 1. compile + link with the usual flag soup; the exit code proves -D -I -isystem -include all took effect.
  check "compile -c -o with flags" "$nfcc" -O2 -g -Wall -Wextra -Wno-unused -w -pipe -pthread -m64 -fPIC -fno-strict-aliasing \
      -fwrapv -fvisibility=hidden -fno-omit-frame-pointer -std=c99 -DEXTRA=100 -Iinc -isystem sys -include pre.h -c main.c -o main.o
  check "compile util.c" "$nfcc" -c util.c -o util.o
  check "link objects -o" "$nfcc" main.o util.o -o prog
  ./prog >out.txt; rc=$?
  if [ $rc = 1 ] && [ "$(cat out.txt)" = 143 ]; then ok "run: exit 1, prints 143"; else bad "run" "rc=$rc out=$(cat out.txt)"; fi
  check "-D value / -I dir as separate arguments" "$nfcc" -D EXTRA=1 -I inc -isystem sys -include pre.h -c main.c -o sep.o
  check "-U overrides" "$nfcc" -DEXTRA=1 -UEXTRA -DEXTRA=2 -Iinc -isystem sys -include pre.h -c main.c -o u.o
  check "compile+link in one command, several .c" "$nfcc" -DEXTRA=100 -Iinc -isystem sys -include pre.h main.c util.c -lm -o oneshot
  ./oneshot >/dev/null; [ $? = 1 ] && ok "one-step build runs" || bad "one-step build runs" "wrong exit code"
  check "no -o with -c names the object after the source" bash -c "cd '$w' && mkdir -p nolo && cp util.c util.h nolo/ && cd nolo && '$nfcc' -c util.c && test -f util.o"
  rejects "-o with -c and two sources" "multiple files" -c util.c main.c -o rej.o

  # 2. dependency files
  check "-MMD -MP -MF -MT" "$nfcc" -DEXTRA=1 -Iinc -isystem sys -include pre.h -MMD -MP -MF dep1.d -MT custom.o -c main.c -o d1.o
  if grep -q '^custom.o:' dep1.d && grep -q 'util.h' dep1.d && grep -q 'inc/cfg.h' dep1.d && ! grep -q 'sys/sysh.h' dep1.d \
     && grep -q '^util.h:' dep1.d; then ok "-MMD: target, user headers, no system header, phony targets"
  else bad "-MMD dependency file" "$(tr '\n' ' ' < dep1.d)"; fi
  check "-MD default file name" "$nfcc" -DEXTRA=1 -Iinc -isystem sys -include pre.h -MD -c main.c -o dd.o
  if [ -f dd.d ] && grep -q '^dd.o:' dd.d && grep -q 'sys/sysh.h' dd.d; then ok "-MD: dd.d, target dd.o, system headers kept"
  else bad "-MD default" "$(tr '\n' ' ' < dd.d 2>/dev/null)"; fi

  # 3. a Makefile the way a project writes it: CC=nfcc, -MMD, include the .d files, ar for the library.
  mkdir -p mk && cd mk || exit 1
  cp ../util.c ../util.h ../main.c ../pre.h . && cp -r ../inc ../sys .
  cat > Makefile <<'EOF'
CFLAGS = -O2 -g -Wall -DEXTRA=100 -Iinc -isystem sys -include pre.h
OBJS = main.o
all: prog
%.o: %.c
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@
libutil.a: util.o
	$(AR) rcs $@ $^
prog: $(OBJS) libutil.a
	$(CC) -o $@ $(OBJS) -L. -lutil -lm
-include $(OBJS:.o=.d) util.d
clean:
	rm -f *.o *.d *.a prog
EOF
  if make CC="$nfcc" >make1.log 2>&1 && ./prog >/dev/null; [ $? = 1 ]; then ok "make CC=nfcc builds and the program runs"
  else bad "make CC=nfcc" "$(tail -3 make1.log | tr '\n' ' ')"; fi
  [ -f main.d ] && [ -f util.d ] && ok "make: .d files written" || bad "make: .d files" "missing"
  if make CC="$nfcc" 2>&1 | grep -q "Nothing to be done\|is up to date"; then ok "make: second run is a no-op"
  else bad "make: second run" "rebuilt"; fi
  sleep 1; touch util.h
  make CC="$nfcc" >make2.log 2>&1
  if grep -q 'main.c' make2.log && grep -q 'util.c' make2.log; then ok "make: touching a header rebuilds the dependents (via -MMD)"
  else bad "make: header dependency" "$(tr '\n' ' ' < make2.log)"; fi
  cd "$w" || exit 1

  # 4. static archive + -L/-l, shared object
  mkdir -p lib && "$nfcc" -c util.c -o lib/util.o && ar rcs lib/libu.a lib/util.o
  check "link with -L -l static archive" "$nfcc" -DEXTRA=100 -Iinc -isystem sys -include pre.h main.c -Llib -lu -o viaar
  ./viaar >/dev/null; [ $? = 1 ] && ok "archive-linked program runs" || bad "archive-linked program" "wrong exit"
  cat > so.c <<'EOF'
int so_value = 5;
int so_get(void) { return so_value + 4; }
EOF
  cat > soterm.c <<'EOF'
int so_get(void);
int main(void) { return so_get(); }
EOF
  check "-fPIC -shared" bash -c "'$nfcc' -fPIC -c so.c -o so.o && '$nfcc' -shared so.o -o libso.so"
  check "link against the shared object" "$nfcc" soterm.c -L. -lso -Wl,-rpath,"$w" -o soterm
  ./soterm; [ $? = 9 ] && ok "shared object works" || bad "shared object" "wrong exit"

  # 5. preprocessing, language, stdin, queries
  check "-E goes to the host preprocessor" bash -c "'$nfcc' -E -P -DEXTRA=1 -Iinc -isystem sys -include pre.h main.c | tr -d ' \n' | grep -q 'util_add(30,5)'"
  check "-E -dM - (autoconf macro probe)" bash -c "echo | '$nfcc' -E -dM -x c - | grep -q __STDC__"
  check "-M passes through" bash -c "'$nfcc' -M -Iinc -isystem sys -include pre.h main.c | grep -q util.h"
  check "-x c with a non-.c name" bash -c "cp util.c util.txt && '$nfcc' -x c -c util.txt -o xc.o"
  check "-x c - (stdin)" bash -c "echo 'int f(void){return 3;}' | '$nfcc' -x c -c - -o stdin.o && test -s stdin.o"
  check "--version" bash -c "'$nfcc' --version | head -1 | grep -q nfcc"
  check "-dumpmachine" bash -c "test \"\$('$nfcc' -dumpmachine)\" = \"\$(cc -dumpmachine)\""
  check "-dumpversion" bash -c "'$nfcc' -dumpversion | grep -q '^[0-9]'"
  check "-v alone" bash -c "'$nfcc' -v 2>&1 | grep -q 'version'"
  # autoconf-style probes: tiny program compile/link/run, no output name -> a.out
  mkdir -p conf && echo 'int main(void) { return 0; }' > conf/conftest.c
  check "autoconf probe: compile, link, run conftest" bash -c "cd conf && '$nfcc' conftest.c -o conftest && ./conftest && '$nfcc' conftest.c && ./a.out && '$nfcc' -c conftest.c && test -f conftest.o"
  check "autoconf probe: -Werror -Wall is accepted" bash -c "cd conf && '$nfcc' -Werror -Wall -Wextra -c conftest.c -o /dev/null"
  check "autoconf probe: a failing compile fails" bash -c "cd conf && echo 'int main(void) { return x; }' > bad.c && ! '$nfcc' -c bad.c -o bad.o"
  # a real C syntax error must not be swallowed
  echo 'int main( { }' > conf/syn.c
  check "syntax error is an error" bash -c "cd conf && ! '$nfcc' -c syn.c -o syn.o"

  # 6. -S, response files, -Wp,/-Wa,, -O/-g
  check "-S writes assembly named after the source" bash -c "cd '$w' && mkdir -p sdir && cp util.c util.h sdir/ && cd sdir && '$nfcc' -S util.c && grep -q util_add util.s && ! test -e util.o"
  check "-S -o names the assembly file" "$nfcc" -S util.c -o util_out.s
  check "-S output assembles and links into a working program" bash -c "'$nfcc' -DEXTRA=100 -Iinc -isystem sys -include pre.h -c main.c -o smain.o && cc -c util_out.s -o sutil.o && '$nfcc' smain.o sutil.o -o sprog && ./sprog >/dev/null; test \$? = 1"
  check "-S -o - writes to stdout" bash -c "'$nfcc' -S util.c -o - | grep -q util_add"
  check "-S with several sources gives one .s each" bash -c "cd '$w' && mkdir -p smulti && cp util.c util.h so.c smulti/ && cd smulti && '$nfcc' -S util.c so.c && test -s util.s && test -s so.s"
  rejects "-S with -o and two sources" "multiple files" -S util.c main.c -o rej.o
  check "-S -MMD writes the dependency file" bash -c "cd '$w' && '$nfcc' -S -MMD -MF sdep.d -DEXTRA=1 -Iinc -isystem sys -include pre.h main.c -o sdep.s && grep -q util.h sdep.d && test -s sdep.s"
  mkdir -p "inc dir" && cp inc/cfg.h "inc dir/"
  printf '%s\n' '-DEXTRA=100 -I"inc dir"' "-isystem 'sys'" '@rsp_inner.txt' > rsp_outer.txt
  printf '%s\n' '-include' 'pre.h -c' > rsp_inner.txt
  check "@file: quotes, newlines and nested @file" "$nfcc" @rsp_outer.txt main.c -o rsp.o
  check "@file: the options took effect" bash -c "'$nfcc' rsp.o util.o -o rspprog && ./rspprog >/dev/null; test \$? = 1"
  printf '%s' 'int main(void) { return 5; }' > "main five.c"
  printf '%s\n' '"main five.c" -o five\ prog' > rsp_names.txt
  check "@file: a quoted name and a backslash-escaped space" bash -c "'$nfcc' @rsp_names.txt && ./five\ prog; test \$? = 5"
  printf '%s\n' -DEXTRA=7 > rsp_d.txt
  echo 'int main(void) { return EXTRA; }' > rv.c
  check "@file with ordinary arguments" bash -c "'$nfcc' @rsp_d.txt rv.c -o rv && ./rv; test \$? = 7"
  check "@file: a later option overrides the response file's" bash -c "'$nfcc' @rsp_d.txt -UEXTRA -DEXTRA=9 rv.c -o rv && ./rv; test \$? = 9"
  rejects "unreadable response file" "@no_such_response_file" @no_such_response_file -c util.c -o rej.o
  check "-Wp,-D,-I,-include" "$nfcc" -Wp,-DEXTRA=100,-Iinc,-isystem,sys,-include,pre.h -c main.c -o wp.o
  check "-Wp,-MMD,file" bash -c "'$nfcc' -Wp,-DEXTRA=1,-Iinc,-isystem,sys,-include,pre.h,-MMD,wp.d -c main.c -o wp2.o && grep -q util.h wp.d"
  check "-Wa,... is handed to the assembler" "$nfcc" -Wa,--noexecstack -c util.c -o wa.o
  rejects "-Wp,-foo" "Wp,-foo.*not supported" -Wp,-foo -c util.c -o rej.o
  rejects "-Wp,-DX,-foo (every item is checked)" "'-foo' is not supported" -Wp,-DX,-foo -c util.c -o rej.o
  rejects "-Ofast" "Ofast" -Ofast -c util.c -o rej.o
  rejects "unknown -O" "optimisation" -Oz -c util.c -o rej.o
  printf '%s\n' 'int f(int x) { return x * 3; }' > opt.c
  if [ $b = gcc ]; then
    # The marker -O0 leaves and -O2 drops: the frame pointer rbp on x86-64; on aarch64 the stack frame (sub sp, sp, N).
    fp=rbp; [ "$(uname -m)" = x86_64 ] || fp='sp, sp,'
    "$nfcc" -S opt.c -o opt_def.s; "$nfcc" -O0 -S opt.c -o opt0.s; "$nfcc" -O2 -S opt.c -o opt2.s; "$nfcc" -S -g opt.c -o optg.s
    "$nfcc" -O0 -O3 -S opt.c -o opt03.s; "$nfcc" -O3 -S opt.c -O0 -o opt30.s
    if grep -q "$fp" opt0.s && ! grep -q "$fp" opt2.s && ! grep -q "$fp" opt_def.s; then ok "gcc backend: -O0 is unoptimised, -O2 and the default optimise"
    else bad "gcc backend -O levels" "$fp in -O0: $(grep -c "$fp" opt0.s) -O2: $(grep -c "$fp" opt2.s) default: $(grep -c "$fp" opt_def.s)"; fi
    if ! grep -q "$fp" opt03.s && grep -q "$fp" opt30.s; then ok "gcc backend: the last -O wins"
    else bad "gcc backend: last -O wins" "-O0 -O3 $fp=$(grep -c "$fp" opt03.s), -O3 -O0 $fp=$(grep -c "$fp" opt30.s)"; fi
    if grep -q '\.loc' optg.s && ! grep -q '\.loc' opt2.s; then ok "gcc backend: -g produces debug info, no -g does not"
    else bad "gcc backend -g" ".loc with -g: $(grep -c '\.loc' optg.s) without: $(grep -c '\.loc' opt2.s)"; fi
  else
    check "qbe backend: -O0 -O3 -g are accepted and ignored" "$nfcc" -O0 -O3 -g -c opt.c -o optq.o
  fi
  rm -f "main five.c"

  # 7. unsupported options fail loudly and write nothing
  if [ $b != pathb ]; then rejects "-m32" "m32" -m32 -c util.c -o rej.o
  else
    # Path B sends -m32 to gcc (it is not one of its options): the object is a 32-bit ELF.
    # Only on x86-64: the arm64 gcc has no 32-bit multilib, so -m32 cannot build there.
    if [ "$(uname -m)" != x86_64 ]; then echo "skip pathb -m32 (needs an x86-64 gcc with multilib)"
    elif "$nfcc" -m32 -c util.c -o pb_m32.o 2>/dev/null && file -b pb_m32.o | grep -q 'ELF 32-bit'; then ok "pathb: -m32 is gcc's, the object is ELF32"
    else bad "pathb: -m32 is gcc's, the object is ELF32" "no 32-bit object"; fi
  fi
  rejects "-fsanitize=address" "fsanitize" -fsanitize=address -c util.c -o rej.o
  if [ $b = pathb ] && [ "$(uname -s)" = Linux ]; then   # what it compiles: tests/pathb-omp
    if "$nfcc" -fopenmp -c util.c -o omp.o 2>/dev/null; then ok "pathb: -fopenmp is accepted"; else bad "pathb: -fopenmp is accepted" "the compile failed"; fi
  else rejects "-fopenmp" "fopenmp" -fopenmp -c util.c -o rej.o; fi
  if [ $b = pathb ]; then
    # Path B hands -ffast-math to gcc, which honours it: x != x is folded to 0 for a NaN (IEEE gives 1). -funsigned-char is
    # honoured by Path B, see 7b.
    printf 'int main(void) { volatile double z = 0; double x = z / z; return x != x; }\n' > nan.c
    if "$nfcc" -ffast-math -O2 nan.c -o nan 2>/dev/null && ./nan; then ok "pathb: -ffast-math goes to gcc, which honours it"
    else bad "pathb: -ffast-math goes to gcc, which honours it" "the NaN compare was not folded, or the compile failed"; fi
  else
    rejects "-ffast-math" "ffast-math" -ffast-math -c util.c -o rej.o
    rejects "-funsigned-char" "funsigned-char" -funsigned-char -c util.c -o rej.o
  fi
  rejects "-pedantic-errors" "pedantic-errors" -pedantic-errors -c util.c -o rej.o
  if "$nfcc" -pedantic -c util.c -o ped.o 2>/dev/null; then ok "-pedantic is accepted (a warning option)"
  else bad "-pedantic is accepted" "refused"; fi
  if [ $b = pathb ] && [ "$(uname -s)" = Linux ]; then
    # a section per function and object, so that ld's --gc-sections drops the dead ones: each refers to a symbol nothing defines.
    # dead_sw's jump table must not keep it although main's is in use.
    cat > gcsec.c <<'EOF'
extern int missing(int); extern int missing_v;
int live_z[4]; int live_d = 3; static int st = 7; __thread int tz; __thread int td = 5;
int dead(int x) { return missing(x); }
int *dead_p = &missing_v;
__attribute__((section("mysec"))) int kept(int x) { return x + st++; }
#define SW(F, A) int F(int x) { switch (x) { case 0: return A; case 1: return 9; case 2: return 1; case 3: return 77; case 4: return 8; \
  case 5: return 13; case 6: return 21; } return -1; }
SW(sw, 5) SW(dead_sw, missing(5))
int main(int c, char **v) { live_z[1] = c; tz = 2; return live_z[1] + live_d + kept(1) + sw(c + 2) + tz + td - 96; }
EOF
    if "$nfcc" -O2 -ffunction-sections -fdata-sections gcsec.c -Wl,--gc-sections -o gcsec 2>/dev/null && ./gcsec; then
      ok "pathb: -ffunction-sections -fdata-sections with --gc-sections drops dead code and data"
    else bad "pathb: -ffunction-sections -fdata-sections" "the link kept a dead definition, or the program failed"; fi
    if "$nfcc" -O2 -ffunction-sections -fno-function-sections -fdata-sections -fno-data-sections -S gcsec.c -o gcsec.s 2>/dev/null \
       && ! grep -qE '\.(text|data|bss)\.(main|sw|live)' gcsec.s; then ok "pathb: -fno-function-sections -fno-data-sections, given last, win"
    else bad "pathb: -fno-function-sections" "a section per definition"; fi
  fi
  rejects "--coverage" "coverage" --coverage -c util.c -o rej.o
  rejects "-std=c++17" "C++" -std=c++17 -c util.c -o rej.o
  rejects "-x c++" "c++" -x c++ -c util.c -o rej.o
  rejects ".cpp input" "nfcxx" -c foo.cpp -o rej.o
  rejects "unknown -f option" "fmade-up" -fmade-up-option -c util.c -o rej.o
  rejects "unknown option" "frobnicate" --frobnicate -c util.c -o rej.o
  rejects "no input" "no input" -c -o rej.o
  rejects "-MD without -c" "needs -c" -MD util.c -o rej.o
  # 7b. NFCXX_GCC_PASSTHROUGH=1 (the Linux kernel's build, docs/notes/linux-kernel.md): on the gcc backend the options
  # QBE cannot honour reach gcc, in command-line order; on the qbe backend they are still refused.
  printf 'int main(void) { char c = (char)200; return c > 0 ? 0 : 1; }\n' > uchar.c
  printf 'int g; int *p(void) { return &g; }\n' > pic.c
  if [ $b = gcc ]; then
    if NFCXX_GCC_PASSTHROUGH=1 "$nfcc" -funsigned-char uchar.c -o uchar 2>/dev/null && ./uchar; then
      ok "passthrough: -funsigned-char reaches gcc"
    else bad "passthrough: -funsigned-char reaches gcc" "char stayed signed or the compile failed"; fi
    # gcc takes the last of -fno-PIE ... -fPIC (the kernel's vDSO relies on it): no absolute 32-bit relocation
    if [ "$(uname -m)" = x86_64 ]; then
      if NFCXX_GCC_PASSTHROUGH=1 "$nfcc" -fno-PIE -mcmodel=kernel -fPIC -mcmodel=small -c pic.c -o pic.o 2>/dev/null &&
         ! readelf -rW pic.o | grep -q 'R_X86_64_32S\? '; then ok "passthrough: codegen options keep their order"
      else bad "passthrough: codegen options keep their order" "$(readelf -rW pic.o 2>&1 | grep R_X86 | head -2 | tr '\n' ' ')"; fi
    fi
  elif [ $b = pathb ]; then
    # Path B honours these (docs/notes/nfcc-pathb.md), so the qbe side's refusals do not apply: the compile is accepted and
    # the program runs as with gcc. -funsigned-char: plain char is unsigned (uchar.c returns 0); -mno-sse: checked, and
    # util.c has no SSE code, so it is accepted.
    if "$nfcc" -funsigned-char uchar.c -o uchar 2>/dev/null && ./uchar; then ok "pathb: -funsigned-char honoured"
    else bad "pathb: -funsigned-char honoured" "char stayed signed or the compile failed"; fi
    if "$nfcc" -mno-sse -c util.c -o mnosse.o 2>/dev/null && [ -s mnosse.o ]; then ok "pathb: -mno-sse accepted"
    else bad "pathb: -mno-sse accepted" "the compile failed"; fi
  else
    NFCXX_GCC_PASSTHROUGH=1 rejects "passthrough on qbe: -funsigned-char" "funsigned-char" -funsigned-char -c util.c -o rej.o
    NFCXX_GCC_PASSTHROUGH=1 rejects "passthrough on qbe: -mno-sse" "mno-sse" -mno-sse -c util.c -o rej.o
  fi
  # 8. mixed-type overflow builtins (qbe-prep lowers them on the qbe backend; gcc has them natively)
  cat > mix.c <<'EOC'
int main(void) {
  int x = 7; long a; unsigned u = 4000000000u; int i;
  if (__builtin_add_overflow(x, x, &a) || a != 14) return 1;
  if (!__builtin_add_overflow(u, u, &i)) return 2;
  if (__builtin_mul_overflow(u, 2, &a) || a != 8000000000L) return 3;
  return 0;
}
EOC
  check "mixed-type __builtin_*_overflow compiles, links and is right" bash -c "'$nfcc' mix.c -o mix && ./mix"
  if [ "$b" = gcc ] && [ "$(uname -m)" != x86_64 ]; then echo "skip $b -mavx2 intrinsics (x86-64 only)"; fi
  if [ "$b" = gcc ] && [ "$(uname -m)" = x86_64 ]; then
    # -mavx2 reaches the C compile, so the intrinsics inline (without it gcc: "target specific option mismatch").
    # gcc backend only: QBE ignores the ISA options and cannot compile these intrinsics.
    cat > avx2.c <<'EOF'
#include <immintrin.h>
#include <stdio.h>
__attribute__((noinline)) int f(int a, int b) {
  __m256i x = _mm256_set1_epi32(a), y = _mm256_set1_epi32(b);
  return _mm256_extract_epi32(_mm256_xor_si256(x, y), 0);
}
int main(void) { printf("%d\n", f(12, 10)); return 0; }
EOF
    if out=$("$nfcc" -mavx2 avx2.c -o avx2 2>&1) && [ "$(./avx2)" = 6 ]; then ok "-mavx2 intrinsics inline"
    else bad "-mavx2 intrinsics inline" "$(head -3 <<<"$out" | tr '\n' ' ')"; fi
  fi
  # A weak definition in hand-written C (glibc only: the problem is its <sys/cdefs.h>, and cproc does not parse the Apple SDK's
  # <stdlib.h> here): the qbe preprocess has no __GNUC__, so glibc's <sys/cdefs.h> defines __attribute__
  # away and qbe-cc reads a second, plain preprocess for the weak names. A strong definition in another object wins,
  # whichever comes first on the link line.
  if [ "$(uname -s)" = Linux ]; then
  cat > weak1.c <<'EOC'
#include <stdlib.h>   // a libc header: <sys/cdefs.h> is what defines __attribute__ away
__attribute__((weak)) int pick(void) { return 1; }
int main(void) { return pick() == 2 ? 0 : 3; }
EOC
  echo 'int pick(void) { return 2; }' > weak2.c
  check "a weak definition is overridden by a strong one (weak object first)" bash -c "'$nfcc' weak1.c weak2.c -o weak12 && ./weak12"
  check "a weak definition is overridden by a strong one (strong object first)" bash -c "'$nfcc' weak2.c weak1.c -o weak21 && ./weak21"
  fi
  # --param is an optimiser knob: gcc gets it, QBE ignores it; neither stops the compile.
  echo 'int main(void) { return 0; }' > param.c
  check "--param=name=value is accepted" "$nfcc" --param=early-inlining-insns=100 -c param.c -o param.o
  check "--param name=value is accepted" "$nfcc" --param early-inlining-insns=100 -c param.c -o param.o
  check "-fno-jump-tables -fno-crossjumping are accepted" "$nfcc" -fno-jump-tables -fno-crossjumping -c param.c -o param.o
  # Only with GNU gcc: Apple's gcc is clang, which ignores a knob it does not know instead of failing on it.
  if [ $b = gcc ] && gcc --version 2>&1 | grep -q 'Free Software Foundation'; then
    if out=$("$nfcc" --param=no-such-knob=1 -c param.c -o param.o 2>&1); then bad "gcc backend passes --param on" "an unknown knob was accepted"
    else ok "gcc backend passes --param on (an unknown knob is gcc's error)"; fi
  fi
  cd "$root" || exit 1
done
echo "tests/c/cc-mode: $pass passed, $fail failed"
[ $fail -eq 0 ]
