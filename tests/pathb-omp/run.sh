#!/usr/bin/env bash
# OpenMP on Path B (docs/notes/pathb-openmp.md): programs compiled with -fopenmp, their output compared with NAME.out (what g++
# prints; loops.c's `char` line is by hand: gcc 13 runs no iteration of that loop; so are scan2.out, as gcc 13's program crashes, and
# tile*.out, between*.out, reorder.out, runtime.out, directives.out, apply.out, induct*.out, underscore.out, modifiers.out, macrolines.out, compound.out, taskiteration.out, scaninit*.out, ownreduction.out, categories.out, strict.out, numthreads.out, numthreadslist.out, alloc{vlaobj,vlac}.out and meta*.out, as gcc 13 does not have these directives, taskalloc.out, which gcc 13 crashes on, and variant3.out, whose move-only parameter it refuses; tile.c's order of the iterations is clang's; allmemory.out is by hand: gcc 13 does not wait for every task there; so is the last number of copyref.out: gcc 13 does not align the copies there; nested.out is by hand: gcc 13 crashes on a nested function in a loop, and one in a region sees the variable outside of it, not the copy; vla.out is ours
# with the taskloop that gcc 13 crashes on, the rest compared with gcc). Needs the Path B harness and libgomp.
#   tests/pathb-omp/run.sh
set -u
cd "$(dirname "$0")/../.." || exit 2
t=tests/pathb-omp
case "$(uname -s)-$(uname -m)" in
  Linux-x86_64|Linux-aarch64) ;;
  *) echo "pathb-omp: skipped (OpenMP is compiled on x86-64 and arm64 Linux)"; exit 0 ;;
esac
[ -x build/pathb/cmake/bin/cpfe ] || { echo "pathb-omp: no Path B harness (scripts/setup-pathb.sh)" >&2; exit 2; }
w=$(mktemp -d); trap 'rm -rf "$w"' EXIT
# passive: threads that spin at a barrier make a short program take minutes on a busy machine
export OMP_NUM_THREADS=4 OMP_DYNAMIC=false OMP_CANCELLATION=true OMP_WAIT_POLICY=passive
unset NFCXX_BACKEND

# one SOURCE NAME COMMAND...: build (without a message, or with WARNS=WORDS, with these) and run; the result line goes to a file, so that the cases can run side by side
one() {
  local src=$1 name=$2 out=$1.out r; shift 2
  out=$t/${src%.*}.out
  if ! "$@" "$t/$src" -o "$w/$name" > "$w/$name.log" 2>&1; then r="FAIL $name: build: $(tail -3 "$w/$name.log")"
  elif [ -n "${WARNS:-}" ] && ! tr -s ' \n' '  ' < "$w/$name.log" | tr -s ' ' | grep -q "warning: $WARNS"; then r="FAIL $name: no warning: $(head -3 "$w/$name.log")"
  elif [ -z "${WARNS:-}" ] && [ -s "$w/$name.log" ]; then r="FAIL $name: messages: $(head -3 "$w/$name.log")"
  elif ! timeout 60 "$w/$name" > "$w/$name.txt" 2>&1; then r="FAIL $name: exit status, $(tail -2 "$w/$name.txt")"
  elif ! diff "$out" "$w/$name.txt" > "$w/$name.diff"; then r="FAIL $name: $(head -6 "$w/$name.diff")"
  else r="ok $name"; fi
  echo "$r" > "$w/$name.result"
}
limit() { while [ "$(jobs -rp | wc -l)" -ge "$(nproc)" ]; do wait -n; done; }

for f in loops.c regions.c atomics.c tasks.c target.c ordered.c taskloop.c cancel.c cxx.cpp \
         classes.cpp captures.cpp byvalue.cpp iterators.cpp reductions.c threadprivate.c threadlocal.cpp samename.cpp dependent.c repeat.cpp \
         threadobjects.cpp blockops.cpp blockopsc.c memberops.cpp firsttask.cpp implicit.cpp collapse.cpp collapse2.cpp sections.c sections2.cpp \
         scan.c scan2.cpp taskred.cpp depend2.c depend3.cpp cancel2.cpp cancel3.cpp \
         tile.c tile2.cpp directives.c depend4.c depend5.cpp allocators.c variant.c variant2.cpp meta.c meta2.cpp captured.cpp \
         tile3.cpp taskalloc.cpp scan3.cpp meta3.c variant3.cpp variant4.cpp allocate.c \
         vla.c waitreturn.cpp refglobal.cpp allmemory.c taskred2.c simdvar.cpp nonrect.c firstlast.cpp vlaref.cpp macros.cpp \
         iterloop2.cpp vlaptr.c simdnone.c targetsimd.c detach.c lastcond.cpp lastcondsec.c atomiccmp.c looplast.c loopstep.cpp doacross2.c udr2.cpp cplxred.c cintred.c taskread.c defcls.cpp memloop.cpp atomicany.cpp atomicbool.c defpriv.cpp lineartask.c attributes.cpp variantscore.c varianttmpl.cpp smallclauses.c exprobjects.cpp bitfields.cpp bitfields2.cpp variantinst.cpp vlacls.cpp taskdefault.c between.cpp betweenc.c reorder.cpp runtime.cpp declattr.cpp variantdecl.cpp copyref.cpp allocvla.c nested.c variantgen.cpp allocobj.cpp looprange.cpp skewbetween.c skewbetween2.cpp declregion.cpp apply.cpp strict.c betweenspec.cpp betweencls.cpp betweenargs.cpp betweenfriend.cpp betweenfriend2.cpp cancelcleanup.cpp cancelcleanup2.cpp allocthrow.cpp induct.c inductcxx.cpp inductmore.cpp underscore.cpp modifiers.c macrolines.c compound.cpp taskiteration.cpp scaninit.c scaninitcxx.cpp ownreduction.cpp categories.cpp allocvlaobj.cpp allocvlac.c numthreads.c numthreadslist.cpp; do
  for o in 0 2; do limit; one $f "${f%.*}-O$o" ./nfcxx --backend=pathb -O$o -fopenmp & done
done
for o in 0 2; do
  limit; WARNS='a value of type "char \*" cannot be assigned to an entity of type "int"' one gnudecls.c "gnudecls-O$o" ./nfcxx --backend=pathb -O$o -fopenmp &
  limit; WARNS='arithmetic on pointer to void or function type' one voidptr.cpp "voidptr-O$o" ./nfcxx --backend=pathb -O$o -fopenmp &
done
limit; one regions.c nfcc ./nfcc -O2 -fopenmp &
limit; one cxx.cpp plan ./nfcxx -O2 -fopenmp &
limit; one classes.cpp classes-asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address &
limit; one firsttask.cpp firsttask-asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address &
limit; one cancel2.cpp cancel2-asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address &
limit; one scan2.cpp scan2-asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address &
limit; one taskred.cpp taskred-asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address &
limit; one sections2.cpp sections2-asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address &
limit; one captures.cpp captures-asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address &
limit; one runtime.cpp runtime-asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address &
limit; one between.cpp between-asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address &
limit; one cxx.cpp asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address &
for f in ownreduction categories; do limit; one $f.cpp $f-asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address & done
limit; one udr2.cpp udr2-asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address &
# long double: Path B refuses it on arm64 (docs/notes/pathb-longdouble.md)
[ "$(uname -m)" = x86_64 ] && for o in 0 2; do for f in atomiccmpld cplxredld; do limit; one $f.c "$f-O$o" ./nfcxx --backend=pathb -O$o -fopenmp & done; done
[ "$(uname -m)" = x86_64 ] && { limit; one cxx.cpp lto ./nfcxx --backend=pathb -O2 -fopenmp -flto & }
limit; one atomics.c noexcept ./nfcxx --backend=pathb -O2 -fopenmp -fno-exceptions &
for o in 0 2; do limit; one cancel4.cpp "cancel4-O$o" ./nfcxx --backend=pathb -O$o -fopenmp -fno-exceptions & done
limit; one cancelcleanup2.cpp cancelcleanup2-noexcept ./nfcxx --backend=pathb -O2 -fopenmp -fno-exceptions &
limit; one cancel4.cpp cancel4-asan ./nfcxx --backend=pathb -O1 -fopenmp -fno-exceptions -fsanitize=address &
# (no AddressSanitizer run of a program with `depend`: libgomp's own table of dependences is reported as a leak in some runs, with gcc too)
limit; one meta2.cpp meta2-asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address &
for f in taskalloc scan3 variant3; do limit; one $f.cpp $f-asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address & done
limit; one captured.cpp captured-asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address &
for o in 0 2; do limit; one plain.c "plain-O$o" ./nfcxx --backend=pathb -O$o -pthread & done
for o in 0 2; do limit; one vlathreads.c "vlathreads-O$o" ./nfcxx --backend=pathb -O$o -pthread & done
limit; one vlathreads.c vlathreads-nfcc ./nfcc -O2 -pthread &
for f in vla.c vlaref.cpp vlathreads.c firstlast.cpp refglobal.cpp detach.c lastcond.cpp allocvla.c iterloop2.cpp vlaptr.c bitfields.cpp bitfields2.cpp variantinst.cpp vlacls.cpp taskdefault.c between.cpp betweenc.c reorder.cpp runtime.cpp declattr.cpp variantdecl.cpp copyref.cpp variantgen.cpp allocobj.cpp looprange.cpp skewbetween.c skewbetween2.cpp declregion.cpp apply.cpp betweenspec.cpp betweencls.cpp betweenargs.cpp betweenfriend.cpp betweenfriend2.cpp cancelcleanup.cpp cancelcleanup2.cpp allocthrow.cpp induct.c inductcxx.cpp inductmore.cpp allocvlaobj.cpp allocvlac.c; do limit; one $f "${f%.*}-asan" ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address & done
wait

n=0
while IFS='|' read -r dir want; do
  case $dir in \#*|"") continue ;; esac
  n=$((n+1))
  printf 'int f(void) {\n  int i, s = 0, a[9];\n  (void)a;\n#pragma %s\n  for (i = 0; i < 9; i++) s += i;\n  return s;\n}\n' "$dir" > "$w/r$n.c"
  if ./nfcxx --backend=pathb -fopenmp -c "$w/r$n.c" -o "$w/r$n.o" > "$w/r$n.log" 2>&1; then echo "FAIL refused: $dir: was compiled"
  elif [ -e "$w/r$n.o" ]; then echo "FAIL refused: $dir: wrote an object"
  elif ! grep -q -e "unsupported openmp.*$want" -e "pathb-omp: .*$want" "$w/r$n.log"; then echo "FAIL refused: $dir: $(head -2 "$w/r$n.log")"
  else echo "ok refused: $dir"; fi > "$w/r$n.result"
done < $t/refused.txt

# a directive outside of the functions, or of a function that is a template, that cannot be done
file_refused() {   # NAME WORDS PROGRAM [EXTENSION]
  printf "$3" > "$w/$1.${4:-cpp}"
  if ./nfcxx --backend=pathb -fopenmp -c "$w/$1.${4:-cpp}" -o "$w/$1.o" > "$w/$1.log" 2>&1 || [ -e "$w/$1.o" ]; then echo "FAIL $1: was compiled"
  elif ! grep -q -e "pathb-omp: .*$2" -e "unsupported openmp.*$2" -e "error: .*$2" "$w/$1.log"; then echo "FAIL $1: $(head -2 "$w/$1.log")"
  else echo "ok $1"; fi > "$w/$1.result"
}
file_refused tp-auto 'not a static variable' 'template <int N> int f() {\n  int a = N;\n#pragma omp threadprivate(a)\n  return a;\n}\nint main() { return f<1>(); }\n' &
file_refused variant "a variant that the program may" 'int g(int, int);\n#pragma omp declare variant(g) match(construct={parallel})\nint f(int);\nint main() { return f(0); }\n' &
file_refused variant-template 'is incompatible' 'template <class T> T v(T x, T y) { return x + y; }\n#pragma omp declare variant(v<T>) match(construct={parallel})\ntemplate <class T> T g(T) { return 0; }\nint main() { return g(0); }\n' &
file_refused variant-base 'no function `f`' '#pragma omp begin declare variant match(device={kind(host)})\nint f(int x) { return x; }\n#pragma omp end declare variant\nint main() { return 0; }\n' &
file_refused induction-step 'clause `induction`' 'int main() {\n  int x = 0, a[4] = {};\n#pragma omp parallel for induction(+ : x)\n  for (int i = 0; i < 4; i++) x += 2;\n  return x + a[0];\n}\n' &
file_refused induction-section 'clause `induction`' 'int main() {\n  int x = 0, a[4] = {};\n#pragma omp parallel for induction(step(2), + : a[1:2])\n  for (int i = 0; i < 4; i++) x += 2;\n  return x + a[0];\n}\n' &
file_refused induction-unknown 'clause `induction`' 'int main() {\n  int x = 0, a[4] = {};\n#pragma omp parallel for induction(step(2), next : x)\n  for (int i = 0; i < 4; i++) x += 2;\n  return x + a[0];\n}\n' &
file_refused induction-tile 'clause `induction`' 'int main() {\n  int x = 0, a[4] = {};\n#pragma omp parallel for induction(step(2), + : x)\n#pragma omp tile sizes(2)\n  for (int i = 0; i < 4; i++) x += 2;\n  return x + a[0];\n}\n' &
file_refused induction-collector 'syntax that is not understood' '#pragma omp declare induction(next : int) inductor(omp_var += omp_step)\nint main() {\n  int x = 0, a[4] = {};\n#pragma omp parallel for induction(step(2), next : x)\n  for (int i = 0; i < 4; i++) x += 2;\n  return x + a[0];\n}\n' &
file_refused align 'outside of a function' 'int n, m;\n#pragma omp allocate(n) align(3)\nint main() { return n; }\n' &
file_refused variant-instantiation 'not before' 'void v() {}\ntemplate <int N> struct C { void f() {} };\n#pragma omp declare variant(v) match(construct={parallel})\ntemplate struct C<1>;\nint main() { return 0; }\n' &
file_refused between-bound 'bounds depend on `k`' 'int main() {\n  int s = 0;\n#pragma omp parallel for collapse(2) reduction(+ : s)\n  for (int i = 0; i < 4; i++) {\n    int k = i;\n    for (int j = 0; j < k; j++) s++;\n  }\n  return s;\n}\n' &
file_refused variant-virtual 'invalid redeclaration' 'template <int N> struct C {\n  virtual int f() { return 0; }\n#pragma omp begin declare variant match(implementation={vendor(gnu)})\n  virtual int f() { return 2; }\n#pragma omp end declare variant\n};\nint main() { return C<1>().f(); }\n' &
file_refused looprange-more 'more loops than there are' 'int main() {\n  int s = 0;\n#pragma omp fuse looprange(2, 2)\n  {\n    for (int i = 0; i < 3; i++) s++;\n    for (int i = 0; i < 3; i++) s++;\n  }\n  return s;\n}\n' &
file_refused looprange-under 'leaves loops' 'int main() {\n  int s = 0;\n#pragma omp for\n#pragma omp fuse looprange(1, 1)\n  {\n    for (int i = 0; i < 3; i++) s++;\n    for (int i = 0; i < 3; i++) s++;\n  }\n  return s;\n}\n' &
file_refused looprange-reverse 'leaves loops' 'int main() {\n  int s = 0;\n#pragma omp reverse\n#pragma omp fuse looprange(1, 1)\n  {\n    for (int i = 0; i < 3; i++) s++;\n    for (int i = 0; i < 3; i++) s++;\n  }\n  return s;\n}\n' &
file_refused allocate-late 'something else than declarations' '#include <omp.h>\nstruct K { int v; K() : v(1) {} ~K() {} };\nint main() {\n  K k;\n  omp_allocator_handle_t h = omp_init_allocator(omp_default_mem_space, 0, 0);\n#pragma omp allocate(k) allocator(h)\n  return k.v;\n}\n' &
wait
# a declaration is no statement in C, and no loop in C++
file_refused before-variable 'not before a statement' 'int g(int);\nint main(void) {\n#pragma omp parallel\n  int e = g(1);\n  return e;\n}\n' c &
file_refused before-type 'not before a statement' 'int main(void) {\n#pragma omp single\n  typedef int T;\n  return (T)0;\n}\n' c &
file_refused before-variable2 'for' 'int main() {\n#pragma omp parallel for\n  int e = 0;\n  return 0;\n}\n' &
file_refused fuse-other 'something else than loops' 'int main() {\n  int s = 0;\n#pragma omp fuse\n  {\n    for (int i = 0; i < 3; i++) s++;\n    s++;\n  }\n  return s;\n}\n' &
# (gcc refuses these two as well)
file_refused bitfield-inscan 'the bit-field `a` in this clause' 'struct S {\n  int a : 5, n;\n  void f();\n};\nvoid S::f() {\n#pragma omp parallel for simd reduction(inscan, + : a)\n  for (int i = 0; i < 3; i++) a = i;\n}\nint main() { return 0; }\n' &
file_refused bitfield-udr 'no `declare reduction(most' '#pragma omp declare reduction(most : int : omp_out = omp_in)\nstruct S {\n  int a : 5;\n  void f() {\n#pragma omp parallel reduction(most : a)\n    a = 1;\n  }\n};\nint main() { S s; s.f(); }\n' &
wait
file_refused error 'not before\|no statement' '#pragma omp error at(execution)\nint main() { return 0; }\n' &
wait

# an exception that leaves a construct ends the program
printf '#include <cstdio>\n#include <cstdlib>\n#include <exception>\nint main() {\n  std::set_terminate([] { std::_Exit(3); });\n  try {\n#pragma omp parallel\n    throw 1;\n  } catch (int) { return 4; }\n}\n' > "$w/term.cpp"
./nfcxx --backend=pathb -O2 -fopenmp "$w/term.cpp" -o "$w/term" > "$w/term.log" 2>&1; "$w/term"; r=$?
if [ $r = 3 ]; then echo "ok terminate"; else echo "FAIL terminate: status $r: $(head -3 "$w/term.log")"; fi > "$w/term.result"
# two files whose `begin declare variant` lines differ: the linker must not take a function of one for one of the other
for n in 1 2; do
  printf 'inline int p(int x) { return x; }\ntemplate <class T> T q(T x) { return x; }\n#pragma omp begin declare variant match(construct={parallel})\ninline int p(int x) { return x + %s; }\ntemplate <class T> T q(T x) { return x + %s; }\n#pragma omp end declare variant\nint f%s() {\n  int r = 0;\n#pragma omp parallel num_threads(1)\n  r = p(0) * 10 + q(0);\n  return r;\n}\n' $n $n $n > "$w/twofiles$n.cpp"
done
printf 'int f1();\nint f2();\nint main() { return f1() == 11 && f2() == 22 ? 0 : 1; }\n' > "$w/twofiles3.cpp"
if ./nfcxx --backend=pathb -O0 -fopenmp "$w/twofiles1.cpp" "$w/twofiles2.cpp" "$w/twofiles3.cpp" -o "$w/twofiles" > "$w/twofiles.log" 2>&1 && "$w/twofiles"; then echo "ok twofiles"; else echo "FAIL twofiles: $(head -3 "$w/twofiles.log")"; fi > "$w/twofiles.result"

# num_threads(A, B, C), with the region that gets C in another file; a program without a list has nothing of be/nfcxx_ompnest.c, so any
# linker can link it
printf 'void note();\nvoid inner() {\n#pragma omp parallel\n  {\n    note();\n#pragma omp parallel\n    note();\n  }\n}\n' > "$w/nest1.cpp"
printf '#include <omp.h>\nint c[4];\nvoid inner();\nvoid note() {\n#pragma omp atomic\n  c[omp_get_level()]++;\n}\nint main() {\n  omp_set_dynamic(0);\n  omp_set_max_active_levels(4);\n#pragma omp parallel num_threads(2, 3, 2)\n  inner();\n  return c[2] == 6 && c[3] == 12 ? 0 : 1;\n}\n' > "$w/nest2.cpp"
printf 'void note() {}\nvoid inner();\nint main() { inner(); }\n' > "$w/nest3.cpp"
if ./nfcxx --backend=pathb -fopenmp "$w/nest1.cpp" "$w/nest2.cpp" -o "$w/nest" > "$w/nest.log" 2>&1 && "$w/nest"; then echo "ok num_threads list in two files"; else echo "FAIL num_threads list in two files: $(head -3 "$w/nest.log")"; fi > "$w/nest.result"
if ./nfcxx --backend=pathb -fopenmp -c "$w/nest1.cpp" -o "$w/nest1.o" > "$w/nestg.log" 2>&1 && ./nfcxx --backend=pathb -fopenmp -c "$w/nest3.cpp" -o "$w/nest3.o" >> "$w/nestg.log" 2>&1 &&
   g++ -fopenmp "$w/nest1.o" "$w/nest3.o" -o "$w/nestg" >> "$w/nestg.log" 2>&1 && "$w/nestg"; then echo "ok linked by g++"; else echo "FAIL linked by g++: $(head -3 "$w/nestg.log")"; fi > "$w/nestg.result"

# num_threads(strict: N) ends the program where there are fewer threads
printf 'int main() {\n  const char *s = "the end";\n#pragma omp parallel num_threads(2)\n#pragma omp parallel num_threads(strict: 2) message(s)\n  __builtin_puts("went on");\n}\n' > "$w/strict1.cpp"
./nfcxx --backend=pathb -O2 -fopenmp "$w/strict1.cpp" -o "$w/strict1" > "$w/strict1.log" 2>&1; OMP_MAX_ACTIVE_LEVELS=1 "$w/strict1" >> "$w/strict1.log" 2>&1; r=$?
if [ $r = 1 ] && grep -q 'the end' "$w/strict1.log" && ! grep -q 'went on' "$w/strict1.log"; then echo "ok strict1"; else echo "FAIL strict1: status $r: $(head -3 "$w/strict1.log")"; fi > "$w/strict1.result"
# without -fopenmp the pragmas are ignored; a build that goes to gcc says so
printf 'int main() {\n  int n = 0;\n#pragma omp parallel num_threads(4)\n  n = n + 1;\n#ifdef _OPENMP\n  n = 9;\n#endif\n  return n;\n}\n' > "$w/off.cpp"
./nfcxx --backend=pathb "$w/off.cpp" -o "$w/off" > /dev/null 2>&1; "$w/off"; r=$?
if [ $r = 1 ]; then echo "ok without -fopenmp"; else echo "FAIL without -fopenmp: status $r"; fi > "$w/off.result"
# a line that starts with no word of OpenMP: a warning, and nothing else, as with gcc
printf '#pragma omp no_such_thing(1)\nint n;\nint main() {\n#pragma omp NoSuch parallel\n  n++;\n  return n;\n#pragma omp other\n}\n#pragma omp last\n' > "$w/unknown.cpp"
printf '#pragma omp only_this\n' > "$w/only.c"
./nfcxx --backend=pathb -fopenmp "$w/unknown.cpp" -o "$w/unknown" > "$w/unknown.log" 2>&1; "$w/unknown"; r=$?
if [ $r = 1 ] && [ "$(tr -d ' \n' < "$w/unknown.log" | grep -o 'whichisnoOpenMPdirective' | wc -l)" = 4 ]; then echo "ok unknown directives"
else echo "FAIL unknown directives: status $r: $(head -4 "$w/unknown.log")"; fi > "$w/unknown.result"
if ./nfcxx --backend=pathb -fopenmp -c "$w/only.c" -o "$w/only.o" > "$w/only.log" 2>&1 && grep -q warning "$w/only.log"; then echo "ok unknown directive alone"
else echo "FAIL unknown directive alone: $(head -4 "$w/only.log")"; fi > "$w/only.result"
./nfcxx -fopenmp -c "$w/r1.c" -o "$w/fb.o" > "$w/fb.log" 2>&1
if grep -q 'gcc backend.*`#pragma omp` has no effect there' "$w/fb.log"; then echo "ok fallback message"; else echo "FAIL fallback message: $(tail -2 "$w/fb.log")"; fi > "$w/fb.result"

cat "$w"/*.result
fail=$(cat "$w"/*.result | grep -c '^FAIL')
echo "pathb-omp: $(cat "$w"/*.result | grep -c '^ok') passed, $fail failed"
[ "$fail" = 0 ]
