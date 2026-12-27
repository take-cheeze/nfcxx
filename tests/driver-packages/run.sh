#!/usr/bin/env bash
# What the builds of nixpkgs packages found (docs/notes/nix-package.md): each program or object here is a small form of one.
cd "$(dirname "$0")" || exit 1
root=$PWD/../.. fail=0
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
export NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=none
cxx=$root/nfcxx cc=$root/nfcc
x86=0; [ "$(uname -sm)" = "Linux x86_64" ] && x86=1
ok() { echo "ok   $1"; }
bad() { echo "FAIL $1"; head -20 "$tmp/log"; fail=1; }
check() { local name=$1; shift; if "$@" > "$tmp/log" 2>&1; then ok "$name"; else bad "$name"; fi; }
prints() { local want=$1; shift; "$@" > "$tmp/out" 2>&1; cat "$tmp/out"; [ "$(cat "$tmp/out")" = "$want" ]; }

# --- names
names() {
  LC_ALL=C "$cxx" -std=c++20 -c names.cpp -o "$tmp/names.o" && nm "$tmp/names.o" | LC_ALL=C awk '$2 ~ /[TWBD]/ {print $3}' | LC_ALL=C sort > "$tmp/names" &&
    diff <(LC_ALL=C comm -13 "$tmp/names" names.txt) /dev/null
}
[ "$(uname -s)" = Linux ] && check "symbol names are gcc's (class values, names outside ASCII, the C locale)" names
raw_import() { "$cxx" -std=c++20 raw_import.cpp -o "$tmp/ri" && "$tmp/ri"; }
check "lines in raw strings that look like imports" raw_import
frontend() { local v; for v in 17 20 23; do "$cxx" -std=c++$v frontend.cpp -o "$tmp/f" && "$tmp/f" || { echo "c++$v"; return 1; }; done; }
check "operator! in templates, visitors of lambdas, explicit conversions to aggregates" frontend
layout() { local v; for v in 20 23; do "$cxx" -std=c++$v -c layout.cpp -o "$tmp/lay.o" || return 1; done; }
check "layout-compatible classes with bases" layout
const_params() { local o; for o in 0 2; do "$cxx" -O$o const_params.cpp -o "$tmp/cp" && "$tmp/cp" || { echo "-O$o"; return 1; }; done; }
check "conversions of const parameters" const_params
extern_c_vars() { local o; for o in 0 2; do "$cxx" -O$o extern_c_vars.cpp -o "$tmp/ev" && "$tmp/ev" || { echo "-O$o"; return 1; }; done; }
check "one C variable declared in two namespaces" extern_c_vars
inf_nan() { local o; for o in 0 2; do "$cxx" -std=c++23 -O$o inf_nan.cpp -o "$tmp/in" && "$tmp/in" || { echo "-O$o"; return 1; }; done; }
check "infinities and NaNs of every floating type" inf_nan
# CMake (4 and later) gives a C++ link of a program with C files the libraries that a C link names and a C++ one does not, with the
# C link's directories, and asks the linker for both with -Wl,-v.
link_words() { "$@" -Wl,-v 2>&1 | tr ' ' '\n' | tr -d '"' | grep "^-$opt" | sort -u; }
c_libs() (
  "$cc" -c c_libs_part.c -o "$tmp/part.o" && "$cxx" -c c_libs.cpp -o "$tmp/c_libs.o" || exit 1
  echo 'int main(void) { return 0; }' > "$tmp/m.c" && "$cc" -c "$tmp/m.c" -o "$tmp/m.o" || exit 1
  opt=l; link_words "$cc" "$tmp/m.o" -o "$tmp/m" > "$tmp/c.l"; link_words "$cxx" "$tmp/m.o" -o "$tmp/m" > "$tmp/cxx.l"
  opt=L; dirs=$(link_words "$cc" "$tmp/m.o" -o "$tmp/m")
  test -s "$tmp/c.l" && test -s "$tmp/cxx.l" || { echo "no library in the link's -v"; exit 1; }
  # shellcheck disable=SC2046,SC2086
  "$cxx" "$tmp/c_libs.o" "$tmp/part.o" -o "$tmp/c_libs" $(comm -23 "$tmp/c.l" "$tmp/cxx.l" | grep -v gcc) $dirs && "$tmp/c_libs"
)
[ "$(uname -s)" = Linux ] && check "a C++ link with the libraries of a C one (CMake)" c_libs
same_name() ( # (the files have one time, as in a Nix build)
  cp -r same_name "$tmp/sn" && find "$tmp/sn" -type f -exec touch -d @1 {} + && cd "$tmp/sn" || return 1
  local o; for o in 0 2; do
    "$cxx" -O$o -c a/unit.cpp -o a.o && "$cxx" -O$o -c b/unit.cpp -o b.o && "$cxx" main.cpp a.o b.o -o sn && ./sn || { echo "-O$o"; return 1; }
  done
)
check "two files of one name" same_name
strings() { "$cxx" -std=c++26 -freflection strings_a.cpp strings_b.cpp -o "$tmp/s" && prints "abc xyzw 0" "$tmp/s"; }
check "static strings of two files" strings
locals() {
  local o; for o in -O0 -O2; do "$cxx" $o -std=c++17 local_static.cpp -o "$tmp/l" && "$tmp/l" || { echo "$o: wrong result"; return 1; }; done
  "$cxx" -O0 -std=c++17 -c local_static.cpp -o "$tmp/l.o" && nm "$tmp/l.o" > "$tmp/lnames" || return 1
  for o in _ZN1TIXadL_ZZ1fIcEiT_E3tabEEE3getEi _ZN1TIXadL_ZZ1gIiEiT_E3tab_0EEE3getEi _ZN1TIXadL_ZZN1C1mEvE1qEEE3getEi _ZN1TIXadL_ZZZ1kvENKUlvE_clEvE3tabEEE3getEi; do
    grep -q " $o\$" "$tmp/lnames" || { echo "no $o"; return 1; }
  done
}
[ "$(uname -s)" = Linux ] && check "static variables of functions as template arguments" locals

# --- classes by value: with this compiler's objects alone, and with g++'s on each side
if [ $x86 = 1 ]; then
  classes() {
    local o=$1
    "$cxx" "$o" -c classes_a.cpp -o "$tmp/na.o" && "$cxx" "$o" -c classes_b.cpp -o "$tmp/nb.o" && "$cxx" "$tmp/na.o" "$tmp/nb.o" -o "$tmp/c" && "$tmp/c" || return 1
    g++ "$o" -w -c classes_a.cpp -o "$tmp/ga.o" 2>/dev/null && g++ "$o" -w -c classes_b.cpp -o "$tmp/gb.o" || return 0   # (no _Float16)
    g++ "$tmp/na.o" "$tmp/gb.o" -o "$tmp/c" && "$tmp/c" && g++ "$tmp/ga.o" "$tmp/nb.o" -o "$tmp/c" && "$tmp/c"
  }
  check "classes with half floats or padding by value, -O0" classes -O0
  check "classes with half floats or padding by value, -O2" classes -O2
fi

# --- C
check "__has_extension in C" "$cc" -c extension.c -o "$tmp/e.o"
inlines() {
  local o; for o in -O0 -g -O2; do "$cc" $o inline_a.c inline_b.c -o "$tmp/i" && "$tmp/i" || { echo "$o"; return 1; }; done
  printf 'extern inline int get(void) { return 1; }\nint use(void) { return get(); }\n' > "$tmp/g.c"
  "$cc" -std=gnu89 -c "$tmp/g.c" -o "$tmp/g.o" && ! nm "$tmp/g.o" | grep ' [TW] get$'
}
check "C99 inline definitions" inlines
if [ $x86 = 1 ]; then
  run_c() { "$cc" "$@" -o "$tmp/r" && "$tmp/r"; }
  check "asm: %= in several functions" run_c -O2 asm_unique.c
  check "a vector element whose number is not a constant" run_c -O2 selector.c
  asm_class() { local o; for o in 0 2; do "$cxx" -O$o asm_class.cpp -o "$tmp/ac" && "$tmp/ac" || { echo "-O$o"; return 1; }; done; }
  check "class objects in the register operands of an asm" asm_class
  asm_v() { local o; for o in 0 2; do "$cxx" -O$o asm_v.cpp -o "$tmp/av" && "$tmp/av" || { echo "-O$o"; return 1; }; done; }
  check "asm: the v constraint" asm_v
  check "asm: %cc, %v, {att|intel}, X and vector operands" run_c -O2 asm_operands.c
  grep -qw avx /proc/cpuinfo 2>/dev/null && check "asm: the same, -mavx" run_c -O2 -mavx asm_operands.c
  target() {
    "$cc" -O2 target.c -c -o "$tmp/t.o" && "$cc" -O2 -DBAD -mavx2 target.c -c -o "$tmp/t.o" || return 1
    if "$cc" -O2 -DBAD target.c -c -o "$tmp/t.o" 2> "$tmp/err"; then echo "compiled"; return 1; fi
    cat "$tmp/err"; grep -q 'target specific option mismatch' "$tmp/err"
  }
  check "an intrinsic without its instruction set" target
  bf16() { "$cxx" -O2 bf16.cpp -o "$tmp/bf" 2> "$tmp/err" && "$tmp/bf" || { cat "$tmp/err"; grep -q "__bf16\|undefined" "$tmp/err" && ! echo "__bf16 x;" | g++ -x c++ -fsyntax-only - 2> /dev/null; }; }
  check "the bfloat16 intrinsics" bf16
  selector_dead() {
    "$cxx" -O2 -std=c++14 selector_dead.cpp -o "$tmp/sd" && "$tmp/sd" || return 1
    if "$cxx" -O2 -std=c++14 -DBAD selector_dead.cpp -o "$tmp/sd" 2> "$tmp/err"; then echo "compiled"; return 1; fi
    cat "$tmp/err"; grep -q 'selector must be an integer constant in the range \[0, 7\]' "$tmp/err"
  }
  check "a vector element out of range is an error where it is not dead" selector_dead
  avx_macro() { "$cc" -mavx -dM -E - < /dev/null | grep -q '__AVX__ 1' && "$cc" -O2 -mavx -c avx.c -o "$tmp/avx.o"; }
  check "nfcc -mavx: the macros, and the helpers' target" avx_macro
  grep -qw avx /proc/cpuinfo 2>/dev/null && check "nfcc -mavx: the program" run_c -O2 -mavx avx.c
fi
# --- the order of the link's options
order() {
  printf 'int zz_a(void) { return 1; }\n' > "$tmp/a.c"; printf 'int zz_b(void) { return 2; }\n' > "$tmp/b.c"
  "$cc" -fPIC -c "$tmp/a.c" -o "$tmp/a.o" && "$cc" -fPIC -c "$tmp/b.c" -o "$tmp/b.o" && ar rcs "$tmp/liba.a" "$tmp/a.o" && ar rcs "$tmp/libb.a" "$tmp/b.o" || return 1
  "$cc" -shared -Wl,--whole-archive "$tmp/liba.a" -Wl,--no-whole-archive "$tmp/libb.a" -o "$tmp/o.so" && nm -D "$tmp/o.so" > "$tmp/syms"
  cat "$tmp/syms"; grep -q ' T zz_a$' "$tmp/syms" && ! grep -q zz_b "$tmp/syms"
}
[ "$(uname -s)" = Linux ] && check "nfcc: --whole-archive is for the archives after it" order
printf 'int x;\n' > "$tmp/w.cpp"
warns() { "$cxx" -wd981 -c "$tmp/w.cpp" -o "$tmp/w.o" 2>&1 | grep 'unknown option -wd981'; }
check "-wd981 is an unknown option" warns

# --- -fsanitize=undefined
report() { # KIND ARG TEXT
  local got; got=$("$tmp/u" "$1" "$2" 2>&1); [[ $got == *"$3"* ]] || { echo "$1 $2: want $3, got $got"; return 1; }
}
cp ubsan.c "$tmp/c.c"; cp ubsan.c "$tmp/x.cpp"
sanitize() { # DRIVER FILE FLAGS...
  local d=$1 f=$2; shift 2
  "$d" "$@" -fsanitize=undefined "$f" -o "$tmp/u" || return 1
  report 0 1 ':7: runtime error: signed integer overflow' && report 0 0 2147483647 && report 1 0 ':8: runtime error: division by zero' &&
    report 1 5 1 && report 2 0 ':9: runtime error: shift exponent' && report 3 1 ':10: runtime error: index out of bounds' &&
    report 4 1 ':11: runtime error: null pointer' && report 5 0 'runtime error: execution reached an unreachable' &&
    report 6 1 ':13: runtime error: value is outside the range' && report 6 0 0 && report 7 1 ':14: runtime error: signed integer overflow: division'
}
for o in -O0 -O2 -g; do
  check "nfcxx -fsanitize=undefined: the reports, $o" sanitize "$cxx" "$tmp/x.cpp" $o
  check "nfcc -fsanitize=undefined: the reports, $o" sanitize "$cc" "$tmp/c.c" $o
done
exit $fail
