#!/usr/bin/env bash
# OpenMP on Path B (docs/notes/pathb-openmp.md): programs compiled with -fopenmp, their output compared with NAME.out (what g++
# prints; loops.c's `char` line is by hand: gcc 13 runs no iteration of that loop). Needs the Path B harness and libgomp.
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

# one SOURCE NAME COMMAND...: build and run; the result line goes to a file, so that the cases can run side by side
one() {
  local src=$1 name=$2 out=$1.out r; shift 2
  out=$t/${src%.*}.out
  if ! "$@" "$t/$src" -o "$w/$name" > "$w/$name.log" 2>&1; then r="FAIL $name: build: $(tail -3 "$w/$name.log")"
  elif [ -s "$w/$name.log" ]; then r="FAIL $name: messages: $(head -3 "$w/$name.log")"
  elif ! timeout 60 "$w/$name" > "$w/$name.txt" 2>&1; then r="FAIL $name: exit status, $(tail -2 "$w/$name.txt")"
  elif ! diff "$out" "$w/$name.txt" > "$w/$name.diff"; then r="FAIL $name: $(head -6 "$w/$name.diff")"
  else r="ok $name"; fi
  echo "$r" > "$w/$name.result"
}
limit() { while [ "$(jobs -rp | wc -l)" -ge "$(nproc)" ]; do wait -n; done; }

for f in loops.c regions.c atomics.c tasks.c target.c ordered.c taskloop.c cancel.c cxx.cpp \
         classes.cpp captures.cpp byvalue.cpp iterators.cpp reductions.c threadprivate.c threadlocal.cpp samename.cpp dependent.c repeat.cpp; do
  for o in 0 2; do limit; one $f "${f%.*}-O$o" ./nfcxx --backend=pathb -O$o -fopenmp & done
done
limit; one regions.c nfcc ./nfcc -O2 -fopenmp &
limit; one cxx.cpp plan ./nfcxx -O2 -fopenmp &
limit; one classes.cpp classes-asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address &
limit; one captures.cpp captures-asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address &
limit; one cxx.cpp asan ./nfcxx --backend=pathb -O1 -fopenmp -fsanitize=address &
[ "$(uname -m)" = x86_64 ] && { limit; one cxx.cpp lto ./nfcxx --backend=pathb -O2 -fopenmp -flto & }
limit; one atomics.c noexcept ./nfcxx --backend=pathb -O2 -fopenmp -fno-exceptions &
for o in 0 2; do limit; one plain.c "plain-O$o" ./nfcxx --backend=pathb -O$o -pthread & done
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
file_refused() {   # NAME WORDS PROGRAM
  printf "$3" > "$w/$1.cpp"
  if ./nfcxx --backend=pathb -fopenmp -c "$w/$1.cpp" -o "$w/$1.o" > "$w/$1.log" 2>&1 || [ -e "$w/$1.o" ]; then echo "FAIL $1: was compiled"
  elif ! grep -q "pathb-omp: .*$2" "$w/$1.log"; then echo "FAIL $1: $(head -2 "$w/$1.log")"
  else echo "ok $1"; fi > "$w/$1.result"
}
file_refused tp-class 'initialized or destroyed by code' 'struct S { int a; S() : a(1) {} ~S() {} } s;\n#pragma omp threadprivate(s)\nint main() { return s.a; }\n' &
file_refused tp-auto 'not a static variable' 'template <int N> int f() {\n  int a = N;\n#pragma omp threadprivate(a)\n  return a;\n}\nint main() { return f<1>(); }\n' &
file_refused udr-block 'declared in a block' 'int main() {\n  struct L { int a; } l = {0};\n#pragma omp declare reduction(+ : L : omp_out.a += omp_in.a)\n#pragma omp parallel for reduction(+ : l)\n  for (int i = 0; i < 5; i++) l.a += i;\n  return l.a;\n}\n' &
file_refused udr-template 'declared in a class template' 'template <class T> struct K {\n  T m;\n#pragma omp declare reduction(jn : T : omp_out += omp_in)\n  T f() { return m; }\n};\nint main() { K<int> k; k.m = 0; return k.f(); }\n' &
file_refused mapper "mapper of the program" 'struct S { int a; };\n#pragma omp declare mapper(S s) map(s.a)\nint main() { return 0; }\n' &
wait

# an exception that leaves a construct ends the program
printf '#include <cstdio>\n#include <cstdlib>\n#include <exception>\nint main() {\n  std::set_terminate([] { std::_Exit(3); });\n  try {\n#pragma omp parallel\n    throw 1;\n  } catch (int) { return 4; }\n}\n' > "$w/term.cpp"
./nfcxx --backend=pathb -O2 -fopenmp "$w/term.cpp" -o "$w/term" > "$w/term.log" 2>&1; "$w/term"; r=$?
if [ $r = 3 ]; then echo "ok terminate"; else echo "FAIL terminate: status $r: $(head -3 "$w/term.log")"; fi > "$w/term.result"
# without -fopenmp the pragmas are ignored; a build that goes to gcc says so
printf 'int main() {\n  int n = 0;\n#pragma omp parallel num_threads(4)\n  n = n + 1;\n#ifdef _OPENMP\n  n = 9;\n#endif\n  return n;\n}\n' > "$w/off.cpp"
./nfcxx --backend=pathb "$w/off.cpp" -o "$w/off" > /dev/null 2>&1; "$w/off"; r=$?
if [ $r = 1 ]; then echo "ok without -fopenmp"; else echo "FAIL without -fopenmp: status $r"; fi > "$w/off.result"
./nfcxx -fopenmp -c "$w/r1.c" -o "$w/fb.o" > "$w/fb.log" 2>&1
if grep -q 'gcc backend.*`#pragma omp` has no effect there' "$w/fb.log"; then echo "ok fallback message"; else echo "FAIL fallback message: $(tail -2 "$w/fb.log")"; fi > "$w/fb.result"

cat "$w"/*.result
fail=$(cat "$w"/*.result | grep -c '^FAIL')
echo "pathb-omp: $(cat "$w"/*.result | grep -c '^ok') passed, $fail failed"
[ "$fail" = 0 ]
