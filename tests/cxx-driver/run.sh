#!/usr/bin/env bash
# nfcxx as the C++ compiler of a build system: the compiler-driver options CMake, ninja and mruby's rake build pass
# (-std=gnu++NN, -pthread, -fexceptions, -W*, -isystem DIR, -MD/-MF/-MT, -E -P). See docs/notes/cxx-driver.md.
#   NFCXX_BACKEND=gcc|pathb   (default: gcc here; the option handling does not depend on the backend)
# Both back ends pass. The prelinker's records (--instantiate=auto, --keep-intermediates) are the EDG route's only, so those checks
# name the gcc backend.
cd "$(dirname "$0")/../.."
root=$PWD; nfcxx=$root/nfcxx
export NFCXX_BACKEND=${NFCXX_BACKEND:-gcc}
# The checks that name the Path B back end, or leave the default one (Path B), run where it is built (scripts/setup-pathb.sh).
have_pathb=""; [ -x "$root/build/pathb/cmake/bin/cpfe" ] && have_pathb=1
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
pass=0; fail=0
ok() { echo "ok   $1"; pass=$((pass + 1)); }
bad() { echo "FAIL $1: $2"; fail=$((fail + 1)); }

mkdir -p "$tmp/sys" "$tmp/src"
printf 'inline int from_sys(void) { return 7; }\n' > "$tmp/sys/sysonly.h"
cat > "$tmp/src/main.cpp" <<'EOF'
#include <sysonly.h>
#include <cstdio>
int main() { return from_sys() + 35; }
EOF
printf 'int add(int a, int b) { return a + b; }\n' > "$tmp/src/a.cpp"

# check NAME CMD...: CMD succeeds
check() { local n=$1; shift; if out=$("$@" 2>&1); then ok "$n"; else bad "$n" "$(head -3 <<<"$out" | tr '\n' ' ')"; fi; }

# 1. CMake's compile line: C++ standard in GNU mode, warnings, pthread, exceptions, PIC, optimisation and defines
check "compile with build-system flags" \
  "$nfcxx" -std=gnu++17 -O2 -g -DNDEBUG -pthread -fPIC -fexceptions -Wall -Wextra -c "$tmp/src/a.cpp" -o "$tmp/a.o"

# -std=gnu++NN has GNU's extensions and -std=c++NN is strict; a C source has gcc's default dialect
cat > "$tmp/src/gnu.cpp" <<'EOF'
#include <complex>
#include <type_traits>
#ifdef __STRICT_ANSI__
#error strict
#endif
static_assert(std::is_integral<__int128>::value, "__int128");
int main() { _Complex double z = 3.0 + 1.0i; return __real__ z == 3 && __imag__ z == 1 ? 0 : 1; }
EOF
for s in gnu++11 gnu++17 gnu++23; do check "-std=$s: GNU's extensions" sh -c "'$nfcxx' -std=$s '$tmp/src/gnu.cpp' -o '$tmp/gnu' && '$tmp/gnu'"; done
if out=$("$nfcxx" -std=c++17 -c "$tmp/src/gnu.cpp" -o "$tmp/gnu.o" 2>&1); then bad "-std=c++17 is strict" "compiled"
elif grep -q strict <<<"$out"; then ok "-std=c++17 is strict"; else bad "-std=c++17 is strict" "$(head -3 <<<"$out")"; fi
printf '#include <unistd.h>\n#ifdef __STRICT_ANSI__\n#error strict\n#endif\nint main(void) { useconds_t u = 0; intptr_t p = 0; return (int)(u + p); }\n' > "$tmp/src/gnuc.c"
check "a C source: gcc's default dialect" sh -c "'$nfcxx' '$tmp/src/gnuc.c' -o '$tmp/gnuc' && '$tmp/gnuc'"

# 2. -isystem DIR as two arguments: the header in DIR is found
check "-isystem DIR (separate argument)" \
  "$nfcxx" -isystem "$tmp/sys" "$tmp/src/main.cpp" -o "$tmp/main"
# -I DIR, -D NAME as separate arguments (mrustc's Makefile), with -MMD: the dependency pass must see the -I too
mkdir -p "$tmp/inc" && printf '#define SEP_N 3\n' > "$tmp/inc/sepdef.h"
printf '#include "sepdef.h"\nint sep_val(void) { return SEP_N; }\n' > "$tmp/src/sep.cpp"
check "-I DIR -MMD -MF (separate argument, dependency pass)" \
  "$nfcxx" -I "$tmp/inc" -c "$tmp/src/sep.cpp" -o "$tmp/sep.o" -MMD -MF "$tmp/sep.d"
grep -q "inc/sepdef.h" "$tmp/sep.d" 2>/dev/null && ok "-I DIR: dependency file lists the header" \
  || bad "-I DIR: dependency file lists the header" "$(cat "$tmp/sep.d" 2>/dev/null)"
check "-D NAME (separate argument)" \
  "$nfcxx" -D SEP_OVERRIDE=1 -U NOTDEFINED -c "$tmp/src/a.cpp" -o "$tmp/sep2.o"
# -Wl,* reaches the host link (order-independent options); the order-dependent ones are refused (eccp puts
# its link options before every object, so --whole-archive would apply to the wrong archive)
printf 'int add(int, int);\nint main() { return add(1, 2) == 3 ? 0 : 1; }\n' > "$tmp/src/wl.cpp"
# ELF linkers take --gc-sections and -z now; Apple's ld takes -dead_strip (and has no -z now).
if [ "$(uname -s)" = Darwin ]; then wl_flags="-Wl,-dead_strip"; else wl_flags="-Wl,--gc-sections -Wl,-z,now"; fi
check "linker section GC and eager binding flags (C++ link)" \
  "$nfcxx" $wl_flags "$tmp/src/wl.cpp" "$tmp/src/a.cpp" -o "$tmp/wl_ok"
if "$nfcxx" "$tmp/src/wl.cpp" "$tmp/src/a.cpp" -Wl,--whole-archive -o "$tmp/wl_refused" >/dev/null 2>&1; then
  bad "-Wl,--whole-archive is refused" "the link succeeded"
else
  ok "-Wl,--whole-archive is refused"
fi
# -static with C++ sources (gcc backend: eccp does not know the option). The program throws, catches and uses typeid, which
# EDG's runtime and the EH shim define as libstdc++ also does; the program's own duplicate definitions stay an error.
if [ "$(uname -s)" = Linux ]; then
  cat > "$tmp/src/st.cpp" <<'EOC'
#include <iostream>
#include <stdexcept>
#include <typeinfo>
int main() {
  try { throw std::runtime_error("boom"); }
  catch (const std::exception &e) {
    std::cout << e.what() << std::endl;
    return typeid(e) == typeid(std::runtime_error) ? 0 : 1;
  }
  return 2;
}
EOC
  if out=$("$nfcxx" -static "$tmp/src/st.cpp" -o "$tmp/st" 2>&1); then
    if ! readelf -dW "$tmp/st" | grep -q NEEDED && [ "$("$tmp/st")" = boom ]; then ok "-static links a C++ program statically"
    else bad "-static links a C++ program statically" "$(readelf -dW "$tmp/st" | grep NEEDED | tr '\n' ' ')"; fi
  else bad "-static links a C++ program statically" "$(head -3 <<<"$out" | tr '\n' ' ')"; fi
  cp "$tmp/src/st.cpp" "$tmp/src/st2.cpp"
  if out=$("$nfcxx" -static "$tmp/src/st.cpp" "$tmp/src/st2.cpp" -o "$tmp/st_dup" 2>&1); then
    bad "-static: two definitions of main are an error" "the link succeeded"
  elif grep -q "multiple definition\|duplicate symbol" <<<"$out"; then ok "-static: two definitions of main are an error"   # (GNU ld's words, nfld's)
  else bad "-static: two definitions of main are an error" "$(head -3 <<<"$out" | tr '\n' ' ')"; fi
  # The other link options eccp does not know: the ELF type and which of the two C++ runtime libraries stay shared.
  linkopt() { # NAME WANT OPTION...: WANT is "TYPE LIBRARY..." of the linked program, which must also run
    local name=$1 want=$2 got l; shift 2
    if ! out=$("$nfcxx" "$@" "$tmp/src/st.cpp" -o "$tmp/st_opt" 2>&1); then bad "$name" "$(head -3 <<<"$out" | tr '\n' ' ')"; return; fi
    got=$(readelf -hW "$tmp/st_opt" | awk '$1 == "Type:" { print $2 }')
    for l in libstdc++ libgcc_s; do readelf -dW "$tmp/st_opt" | grep -q "NEEDED.*$l" && got="$got $l"; done
    if [ "$got" = "$want" ] && [ "$("$tmp/st_opt")" = boom ]; then ok "$name"; else bad "$name" "got '$got', want '$want'"; fi
  }
  linkopt "-static-pie" "DYN" -static-pie
  linkopt "-static-libgcc" "DYN libstdc++" -static-libgcc
  linkopt "-static-libstdc++" "DYN libgcc_s" -static-libstdc++
  linkopt "-static-libstdc++ -static-libgcc" "DYN" -static-libstdc++ -static-libgcc
  linkopt "-shared-libgcc" "DYN libstdc++ libgcc_s" -shared-libgcc
  linkopt "-no-pie" "EXEC libstdc++ libgcc_s" -no-pie
  # -nostartfiles: the program's own _start, which main never follows
  cat > "$tmp/src/nostart.cpp" <<'EOC'
#include <stdlib.h>
extern "C" void _start() { _Exit(7); }
EOC
  "$nfcxx" -nostartfiles "$tmp/src/nostart.cpp" -o "$tmp/nostart" > "$tmp/nostart.log" 2>&1 && "$tmp/nostart"
  got=$?
  [ "$got" -eq 7 ] && ok "-nostartfiles" || bad "-nostartfiles" "exit $got, want 7: $(head -3 "$tmp/nostart.log" | tr '\n' ' ')"
  # -nostdlib: no C library, so a call to puts is an undefined reference
  printf '#include <stdio.h>\nint main() { return puts("x"); }\n' > "$tmp/src/nostdlib.cpp"
  if out=$("$nfcxx" -nostdlib "$tmp/src/nostdlib.cpp" -o "$tmp/nostdlib" 2>&1); then bad "-nostdlib drops the C library" "the link succeeded"
  # (GNU ld's words; nfld's, which names puts only where main is kept: the gcc backend's link has --gc-sections and no entry,
  # and then it is the C library's names that the driver's own objects use)
  elif grep -q "undefined reference.*puts\|undefined symbol \(puts\|malloc\)" <<<"$out"; then ok "-nostdlib drops the C library"
  else bad "-nostdlib drops the C library" "$(head -3 <<<"$out" | tr '\n' ' ')"; fi
fi
# find_package(Torch)'s form: -Wl,--no-as-needed,LIB -Wl,--as-needed keeps LIB in DT_NEEDED although the program does
# not reference it (one --no-as-needed for the whole link; the library stays an input in place). ELF only.
if [ "$(uname -s)" != Darwin ]; then
  mkdir -p "$tmp/nan"
  printf 'int unused_by_main(void) { return 1; }\n' > "$tmp/nan/u.c"
  if cc -shared -fPIC "$tmp/nan/u.c" -o "$tmp/nan/libunused.so" &&
     out=$("$nfcxx" "$tmp/src/wl.cpp" "$tmp/src/a.cpp" -Wl,--no-as-needed,"$tmp/nan/libunused.so" -Wl,--as-needed \
             -Wl,-rpath,"$tmp/nan" -o "$tmp/wl_nan" 2>&1); then
    if readelf -dW "$tmp/wl_nan" | grep -q 'NEEDED.*libunused.so' && "$tmp/wl_nan"; then
      ok "-Wl,--no-as-needed,LIB ... -Wl,--as-needed keeps LIB (find_package(Torch))"
    else bad "-Wl,--no-as-needed,LIB keeps LIB" "$(readelf -dW "$tmp/wl_nan" | grep NEEDED | tr '\n' ' ')"; fi
  else bad "-Wl,--no-as-needed,LIB (link)" "$(head -3 <<<"$out" | tr '\n' ' ')"; fi
  # CMake 4's linker dependency file: a relative path the link writes (it does not exist yet), from the build directory.
  mkdir -p "$tmp/depdir/CMakeFiles/t.dir"
  if out=$(cd "$tmp/depdir" && "$nfcxx" -Wl,--dependency-file=CMakeFiles/t.dir/link.d "$tmp/src/wl.cpp" "$tmp/src/a.cpp" \
             -o "$tmp/wl_dep" 2>&1) && [ -s "$tmp/depdir/CMakeFiles/t.dir/link.d" ]; then
    ok "-Wl,--dependency-file=RELATIVE is written where CMake reads it"
  else bad "-Wl,--dependency-file=RELATIVE" "$(head -3 <<<"$out" | tr '\n' ' ')"; fi
fi
if [ -x "$tmp/main" ]; then
  "$tmp/main"; got=$?
  [ "$got" -eq 42 ] && ok "-isystem header is used (exit 42)" || bad "-isystem header is used" "exit $got, want 42"
fi
# the default backend, not named (its own plan, scripts/nfcxx-pathb.rb), and no fallback to gcc: the plan passes the directory on
printf '#include <sys_only.h>\nint main(void) { return SYS_ONLY - 7; }\n' > "$tmp/src/sysdir.cpp"; cp "$tmp/src/sysdir.cpp" "$tmp/src/sysdir.c"
printf '#define SYS_ONLY 7\n' > "$tmp/sys/sys_only.h"
[ -n "$have_pathb" ] || echo "skip default and Path B back ends: Path B is not built"
for opt in "-isystem $tmp/sys" "-isystem$tmp/sys" "-idirafter $tmp/sys" "-idirafter$tmp/sys" "-iquote $tmp/inc -isystem $tmp/sys"; do
  [ -n "$have_pathb" ] || break
  for s in cpp c; do
    # shellcheck disable=SC2016,SC2086
    check "default backend: ${opt//$tmp\//} (.$s)" env -u NFCXX_BACKEND NFCXX_PATHB_FALLBACK=none sh -c '"$0" -o "$@" && "$1"' "$nfcxx" "$tmp/sysdir" $opt "$tmp/src/sysdir.$s"
  done
done
# What a build system asks before it compiles (scripts/nfcxx-query.rb): Meson knows a compiler by the words of --version
nfcc=$root/nfcc
for cc in "$nfcxx" "$nfcc"; do
  n=${cc##*/}
  # (macOS's g++ is clang, and is not named as a GNU one)
  if g++ --version 2>&1 | grep -q 'Free Software Foundation'; then
    "$cc" --version 2>&1 | grep -q 'Free Software Foundation' && ok "$n --version names the GNU host compiler" || bad "$n --version" "no Free Software Foundation"
  else
    "$cc" --version 2>&1 | grep -q 'Free Software Foundation' && bad "$n --version" "a GNU compiler named that is not there" || ok "$n --version names no GNU compiler"
  fi
  [ "$("$cc" -dumpmachine 2>&1)" = "$(g++ -dumpmachine)" ] && ok "$n -dumpmachine" || bad "$n -dumpmachine" "$("$cc" -dumpmachine 2>&1 | head -1)"
  [ "$("$cc" -print-file-name=libc.so.6 2>&1)" = "$(g++ -print-file-name=libc.so.6)" ] && ok "$n -print-file-name" || bad "$n -print-file-name" "differs"
  "$cc" -Wl,--version 2>&1 | grep -qi 'ld\|gold\|linker' && ok "$n -Wl,--version" || bad "$n -Wl,--version" "no linker's name"
  "$cc" -E -v -x c++ /dev/null 2>&1 | grep -q '^#include <...> search starts here' && ok "$n -E -v" || bad "$n -E -v" "no search list"
done
# -pthread defines _REENTRANT (autoconf's AX_PTHREAD looks at it), on every back end
printf '#ifndef _REENTRANT\n#error no _REENTRANT\n#endif\nint main(void) { return 0; }\n' > "$tmp/src/pt.cpp"; cp "$tmp/src/pt.cpp" "$tmp/src/pt.c"
for b in ${have_pathb:+"" pathb} gcc; do
  check "-pthread's _REENTRANT (nfcxx, ${b:-default} backend)" env -u NFCXX_BACKEND ${b:+NFCXX_BACKEND=$b} "$nfcxx" -pthread "$tmp/src/pt.cpp" -o "$tmp/pt"
  check "-pthread's _REENTRANT (nfcc, ${b:-default} backend)" env -u NFCC_BACKEND ${b:+NFCC_BACKEND=$b} "$nfcc" -pthread "$tmp/src/pt.c" -o "$tmp/pt"
done
# A precompiled header (scripts/nfcxx-pch.rb), as CMake's target_precompile_headers makes and uses it
printf '#ifndef PRE\n#define PRE 5\n#endif\ninline int pre(void) { return PRE; }\n' > "$tmp/src/pre.hxx"
printf 'int main() { return pre() - 5; }\n' > "$tmp/src/usepre.cpp"
# warnings: none about a GCC pragma that the front end does not know (GCC gives none by default), and none at all with -w
printf '#pragma GCC diagnostic push\n#pragma GCC frob\nint f(void) { return 0; return 1; }\n' > "$tmp/src/warn.c"; cp "$tmp/src/warn.c" "$tmp/src/warn.cpp"
for b in ${have_pathb:+pathb} gcc; do for n in nfcxx nfcc; do
  [ $n$b = nfccgcc ] && continue   # gcc reads the C there
  cc=$nfcxx x=cpp; [ $n = nfcc ] && { cc=${nfcxx%nfcxx}nfcc; x=c; }
  out=$(NFCXX_BACKEND=$b NFCC_BACKEND=$b "$cc" -c "$tmp/src/warn.$x" -o "$tmp/warn.o" 2>&1)
  if [ $b = gcc ]; then :   # eccp's command is EDG's own there
  elif [[ $out == *unreachable* && $out != *pragma* ]]; then ok "$n ($b): no warning about a GCC pragma"; else bad "$n ($b): no warning about a GCC pragma" "$out"; fi
  out=$(NFCXX_BACKEND=$b NFCC_BACKEND=$b "$cc" -w -c "$tmp/src/warn.$x" -o "$tmp/warn.o" 2>&1)
  if [ -z "$out" ] && [ -s "$tmp/warn.o" ]; then ok "$n ($b): -w gives no warnings"; else bad "$n ($b): -w gives no warnings" "$out"; fi
done; done
# an error message is one line, as GCC's: checks of build systems and tests look for its text (not eccp's: its command is EDG's own)
printf 'static_assert(sizeof(int) == 1, "a message that is longer than the eighty columns of a terminal, all of it on the same line");\n' > "$tmp/src/long.cpp"
if [ -n "$have_pathb" ]; then
  out=$(env -u NFCXX_BACKEND NFCXX_PATHB_FALLBACK=none "$nfcxx" -c "$tmp/src/long.cpp" -o "$tmp/long.o" 2>&1)
  if grep -q 'long.cpp.*static assertion failed.*a message that is longer .* on the same line' <<<"$out"; then ok "an error message is not wrapped"; else bad "an error message is not wrapped" "$out"; fi
fi
for b in ${have_pathb:+""} gcc; do
check "-x c++-header makes X.gch and its dependency file (${b:-default} backend)" env -u NFCXX_BACKEND ${b:+NFCXX_BACKEND=$b} sh -c '"$0" -x c++-header -MD -MF "$1/pre.d" -o "$1/src/pre.hxx.gch" -c "$1/src/pre.hxx" && [ -s "$1/src/pre.hxx.gch" ] && grep -q pre.hxx "$1/pre.d"' "$nfcxx" "$tmp"
done
check "a source with -include X, X.gch there" sh -c '"$0" -Winvalid-pch -include "$1/src/pre.hxx" "$1/src/usepre.cpp" -o "$1/usepre" && "$1/usepre"' "$nfcxx" "$tmp"
printf 'int broken(\n' > "$tmp/src/badpre.hxx"
if "$nfcxx" -x c++-header "$tmp/src/badpre.hxx" -o "$tmp/src/badpre.hxx.gch" > /dev/null 2>&1; then bad "an error in a precompiled header" "accepted"; else ok "an error in a precompiled header"; fi
# A C library that nfcc links does not depend on the C++ library, also where the linker's --as-needed is off (nixpkgs)
if [ "$(uname -s)" = Linux ]; then
  printf 'int three(void) { return 3; }\n' > "$tmp/src/lib3.c"
  check "nfcc -shared does not need libstdc++" sh -c '"$0" -shared -fPIC -Wl,--no-as-needed "$1/src/lib3.c" -o "$1/lib3.so" && ! readelf -d "$1/lib3.so" | grep "stdc++"' "$nfcc" "$tmp"
fi
# -iquote DIR and -idirafter DIR (separate and joined): DIR is an include directory, not an input file
printf '#include "sepdef.h"\nint main() { return SEP_N == 3 ? 0 : 1; }\n' > "$tmp/src/quote.cpp"
for opt in -iquote -idirafter; do
  check "$opt DIR (separate argument)" "$nfcxx" "$opt" "$tmp/inc" "$tmp/src/quote.cpp" -o "$tmp/quote_sep"
  check "${opt}DIR (joined)" "$nfcxx" "$opt$tmp/inc" "$tmp/src/quote.cpp" -o "$tmp/quote_joined"
done
# CMake's -ffunction-sections -fdata-sections (with --gc-sections at the link): a section per function
printf 'int sec_foo(int x) { return x * 3; }\nint sec_bar(int x) { return x + 1; }\n' > "$tmp/src/sec.cpp"
check "-ffunction-sections -fdata-sections" \
  "$nfcxx" -O2 -ffunction-sections -fdata-sections -c "$tmp/src/sec.cpp" -o "$tmp/sec.o"
if [ "$NFCXX_BACKEND" = gcc ] && [ "$(uname -s)" != Darwin ] && [ -s "$tmp/sec.o" ]; then
  n=$(objdump -h "$tmp/sec.o" | grep -cE '\.text\._Z7sec_(foo|bar)i')
  [ "$n" -eq 2 ] && ok "-ffunction-sections: one section per function" || bad "-ffunction-sections" "$n sections, want 2"
fi
if [ "$NFCXX_BACKEND" != gcc ] && [ "$(uname -s)" = Linux ]; then
  # Path B: the dead functions refer to a symbol nothing defines, one of them from a try block (its exception table goes with it)
  cat > "$tmp/src/gcsec.cpp" <<'EOF'
#include <stdexcept>
int missing(int);
int dead(int x) { return missing(x); }
int dead_eh(int x) { try { return missing(x); } catch (const std::runtime_error &) { return 1; } }
int live(int x) { if (x > 100) throw std::runtime_error("big"); return x + x; }
int main() { try { if (live(4) != 8) return 1; live(101); } catch (const std::exception &) { return 0; } return 2; }
EOF
  check "Path B: -ffunction-sections with --gc-sections drops dead functions" sh -c "'$nfcxx' --backend=pathb -O2 -ffunction-sections \
    -fdata-sections '$tmp/src/gcsec.cpp' -Wl,--gc-sections -o '$tmp/gcsec' && '$tmp/gcsec'"
fi
# -m ISA options: gcc's macros for them (__AVX2__, ...) are the front end's, on both backends, and gcc compiles the
# generated C with them, so an intrinsic of that ISA expands (-mlzcnt with _lzcnt_u32 and no target attribute)
if [ "$(uname -m)" = x86_64 ]; then
  printf '#ifndef __AVX2__\n#error no __AVX2__ with -mavx2\n#endif\nint main() { return 0; }\n' > "$tmp/src/isa.cpp"
  for be in gcc pathb; do
    check "-mavx2 defines __AVX2__ ($be backend)" "$nfcxx" --backend=$be -mavx2 -c "$tmp/src/isa.cpp" -o "$tmp/isa_$be.o"
  done
  check "no -mavx2: no __AVX2__" sh -c "! '$nfcxx' -c '$tmp/src/isa.cpp' -o '$tmp/isa_none.o' 2>/dev/null"
  printf '#include <immintrin.h>\nunsigned f(unsigned x) { return _lzcnt_u32(x); }\nint main(int c, char**) { return f(c) == 31 ? 0 : 1; }\n' \
    > "$tmp/src/lzcnt.cpp"
  check "-mlzcnt: _lzcnt_u32 without a target attribute (gcc backend)" sh -c \
    "'$nfcxx' --backend=gcc -O2 -mlzcnt '$tmp/src/lzcnt.cpp' -o '$tmp/lzcnt' && '$tmp/lzcnt'"
  # __attribute__((target)) on the gcc backend: kept in the generated C, so the function's intrinsics expand there, and
  # not inlined by the front end into main (which has no SSE4.1); GCC's own names of the attribute are accepted
  cat > "$tmp/src/tgt.cpp" <<'EOT'
#include <immintrin.h>
__attribute__((target("sse4.1"))) __m128d ceil_sd(__m128d a, __m128d b) { return _mm_ceil_sd(a, b); }
__attribute__((target("avx512f,avx512bw,avx512dq,avx512vl"))) int wide(int x) { return x + 1; }
__attribute__((target("gfni"), target("no-avx"))) int g(int x) { return x - 1; }
int main() {
  double o[2];
  _mm_storeu_pd(o, ceil_sd(_mm_set1_pd(1.5), _mm_set1_pd(2.25)));
  return o[0] == 3.0 && o[1] == 1.5 ? wide(0) + g(1) - 1 : 1;
}
EOT
  check "__attribute__((target(...))) with intrinsics (gcc backend)" sh -c \
    "'$nfcxx' --backend=gcc -O2 '$tmp/src/tgt.cpp' -o '$tmp/tgt' && '$tmp/tgt'"
  # -fPIC: an atomic add and compare-exchange on an element of a global array with a run-time index (QBE wrote the
  # address as sym(%rip, %reg, 8) for Path B, which the assembler refuses: tests/il/atomic_index.ssa)
  cat > "$tmp/src/atom.cpp" <<'EOT'
#include <atomic>
namespace { std::atomic<unsigned long long> hist[8]; std::atomic<int> flags[8]; }
__attribute__((noinline)) void bump(unsigned i) { hist[i & 7].fetch_add(1, std::memory_order_relaxed); }
__attribute__((noinline)) bool claim(unsigned i) { int e = 0; return flags[i & 7].compare_exchange_strong(e, 1); }
int main(int argc, char**) {
  bump(argc); bump(argc);
  bool first = claim(argc), second = claim(argc);
  return hist[argc & 7].load() == 2 && first && !second ? 0 : 1;
}
EOT
  for be in gcc pathb; do
    check "-fPIC: atomics on an indexed global array ($be backend)" sh -c \
      "'$nfcxx' --backend=$be -O2 -fPIC '$tmp/src/atom.cpp' -o '$tmp/atom_$be' && '$tmp/atom_$be'"
  done
  printf '__attribute__((target("avx9000"))) int f() { return 1; }\nint main() { return f(); }\n' > "$tmp/src/badtgt.cpp"
  check "a target name gcc does not know is an error" sh -c "! '$nfcxx' -c '$tmp/src/badtgt.cpp' -o '$tmp/badtgt.o' 2>/dev/null"
fi

# A program with one object of the gcc backend (what the default backend's fallback makes of a file Path B refuses): a throw
# within the Path B objects is still caught. The gcc object's throw.o (libC.a) pulled libC.a's typeinfo.o, whose RTTI vtables
# then replaced libstdc++'s for the whole program (scripts/pathb-ldrt.rb, libnfcxxedgrt.a).
if [ -e "$root/build/pathb/cmake/bin/eh-tables" ]; then
  cat > "$tmp/src/mixa.cpp" <<'EOT'
#include <stdexcept>
int other(int);
struct Base { virtual ~Base() {} virtual int f() { return 1; } };
struct D : Base { int f() override { return 2; } };
int main(int argc, char**) {
  int r = 0;
  try { if (argc > 0) throw std::runtime_error("x"); } catch (const std::exception& e) { r += 1; }
  try { throw D(); } catch (Base& b) { r += b.f(); }
  return r == 3 && other(2) == 4 ? 0 : 1;
}
EOT
  cat > "$tmp/src/mixb.cpp" <<'EOT'
#include <stdexcept>
int other(int n) {
  try { if (n < 0) throw std::invalid_argument("negative"); } catch (const std::logic_error&) { return -1; }
  return n * 2;
}
EOT
  check "a throw in Path B code with an object of the gcc backend in the program" sh -c \
    "'$nfcxx' --backend=pathb -c '$tmp/src/mixa.cpp' -o '$tmp/mixa.o' && '$nfcxx' --backend=gcc -c '$tmp/src/mixb.cpp' -o '$tmp/mixb.o' && '$nfcxx' --backend=pathb '$tmp/mixa.o' '$tmp/mixb.o' -o '$tmp/mix' && '$tmp/mix'"
fi

# 3. -MD -MT -MF: a dependency file that names the object and the source
check "-MD -MT -MF writes a dependency file" \
  "$nfcxx" -c "$tmp/src/a.cpp" -o "$tmp/d.o" -MD -MT d.o -MF "$tmp/d.d"
if [ -s "$tmp/d.d" ] && grep -q "^d.o:" "$tmp/d.d" && grep -q "a.cpp" "$tmp/d.d"; then
  ok "dependency file content"
else
  bad "dependency file content" "$(cat "$tmp/d.d" 2>/dev/null)"
fi

# 4. -E -P: preprocess only, to a file (mruby's presym step does this with the C++ compiler)
check "-E -P preprocesses to -o" "$nfcxx" -E -P "$tmp/src/a.cpp" -o "$tmp/a.pi"
grep -q "int add(int a, int b)" "$tmp/a.pi" 2>/dev/null && ok "-E output has the source" || bad "-E output has the source" "$(head -2 "$tmp/a.pi" 2>/dev/null)"

# 5. -pthread at link time: the program links and runs
printf '#include <thread>\nint main() { int x = 0; std::thread t([&] { x = 1; }); t.join(); return x; }\n' > "$tmp/src/thr.cpp"
check "-pthread link" "$nfcxx" -pthread "$tmp/src/thr.cpp" -o "$tmp/thr"
if [ -x "$tmp/thr" ]; then "$tmp/thr"; [ $? -eq 1 ] && ok "-pthread program runs" || bad "-pthread program runs" "wrong exit"; fi

# 6. -fPIE -pie (CMake's POSITION_INDEPENDENT_CODE on an executable): links and runs
printf 'int main() { return 3; }\n' > "$tmp/src/hi.cpp"
check "-fPIE -pie link" "$nfcxx" -fPIE -pie "$tmp/src/hi.cpp" -o "$tmp/pie"
if [ -x "$tmp/pie" ]; then "$tmp/pie"; [ $? -eq 3 ] && ok "-fPIE -pie program runs" || bad "-fPIE -pie program runs" "wrong exit"; fi

# 7. -lm after the sources: libm is found by the host linker (eccp's own -l search does not look in /usr/lib/<multiarch>)
printf '#include <cmath>\nint main() { return (int)std::sqrt(16.0); }\n' > "$tmp/src/sq.cpp"
check "-lm link" "$nfcxx" "$tmp/src/sq.cpp" -o "$tmp/sq" -lm
if [ -x "$tmp/sq" ]; then "$tmp/sq"; [ $? -eq 4 ] && ok "-lm program runs" || bad "-lm program runs" "wrong exit"; fi

# 8. -fvisibility (ng-log, lvgl and effekseer use it): accepted and ignored, as nfcc does
check "-fvisibility=hidden -fvisibility-inlines-hidden" \
  "$nfcxx" -fvisibility=hidden -fvisibility-inlines-hidden -c "$tmp/src/a.cpp" -o "$tmp/vis.o"

# 8a. -pipe (ninja's configure.py passes it): accepted and ignored
check "-pipe" "$nfcxx" -pipe -c "$tmp/src/a.cpp" -o "$tmp/pipe.o"

# 8b. -include FILE (EGL/egl.h in Effekseer): the header is found through -isystem and its macros are visible
printf '#define PRE_VALUE 42\n' > "$tmp/sys/pre.h"
printf 'int main() { return PRE_VALUE; }\n' > "$tmp/src/pre_main.cpp"
check "-include FILE" "$nfcxx" -isystem "$tmp/sys" -include pre.h "$tmp/src/pre_main.cpp" -o "$tmp/premain"
if [ -x "$tmp/premain" ]; then "$tmp/premain"; [ $? -eq 42 ] && ok "-include header is used (exit 42)" || bad "-include header is used" "wrong exit"; fi

# 9. CMake's compiler probe: a source on stdin preprocessed with -E -x c++ -
check "-E -x c++ - (stdin)" sh -c "printf 'int probe_marker;\n' | '$nfcxx' -E -x c++ - | grep -q probe_marker"

# 10. -fno-rtti, as GCC has it: the macros are undefined and typeid is an error; virtual calls and exceptions still work
cat > "$tmp/src/nortti.cpp" <<'EOC'
#include <stdexcept>
struct B { virtual ~B() {} virtual int f() { return 1; } };
struct D : B { int f() override { return 2; } };
int main() {
#if defined(__GXX_RTTI) || defined(__cpp_rtti)
  return 1;
#endif
  try { throw D(); } catch (B &b) { if (b.f() != 2) return 2; }
  try { throw std::runtime_error("x"); } catch (const std::exception &e) { return e.what()[0] == 'x' ? 0 : 3; }
  return 4;
}
EOC
check "-fno-rtti: no RTTI macros, exceptions and virtual calls work" \
  sh -c "'$nfcxx' -fno-rtti '$tmp/src/nortti.cpp' -o '$tmp/nortti' && '$tmp/nortti'"
printf '#include <typeinfo>\nstruct A { virtual ~A() {} };\nint main() { A a; return typeid(a) == typeid(A) ? 0 : 1; }\n' > "$tmp/src/typeid.cpp"
if out=$("$nfcxx" -fno-rtti -c "$tmp/src/typeid.cpp" -o "$tmp/r.o" 2>&1); then bad "-fno-rtti: typeid is an error" "compiled"
elif grep -q typeid <<<"$out"; then ok "-fno-rtti: typeid is an error"
else bad "-fno-rtti: typeid is an error" "$(head -3 <<<"$out" | tr '\n' ' ')"; fi
check "-fno-rtti -frtti: the last one wins" \
  sh -c "'$nfcxx' -fno-rtti -frtti '$tmp/src/typeid.cpp' -o '$tmp/rtti' && '$tmp/rtti'"
# -fno-exceptions, as GCC has it: the macros are undefined, throw is an error, and the library's containers still work
cat > "$tmp/src/noexc.cpp" <<'EOC'
#include <functional>
#include <string>
#include <vector>
int live = 0;
struct T { T() { live++; } ~T() { live--; } };
int main() {
#if defined(__EXCEPTIONS) || defined(__cpp_exceptions)
  return 1;
#endif
  { T t; std::vector<std::string> v; for (int i = 0; i < 50; i++) v.push_back(std::to_string(i));
    std::function<int()> f = [&] { return (int)v.size(); }; if (f() != 50 || v[49] != "49" || live != 1) return 2; }
  return live;
}
EOC
check "-fno-exceptions: no exception macros, destructors and containers work" \
  sh -c "'$nfcxx' -fno-exceptions '$tmp/src/noexc.cpp' -o '$tmp/noexc' && '$tmp/noexc'"
printf 'int main() { try { throw 1; } catch (int) { return 0; } return 1; }\n' > "$tmp/src/throw.cpp"
if out=$("$nfcxx" -fno-exceptions -c "$tmp/src/throw.cpp" -o "$tmp/r.o" 2>&1); then bad "-fno-exceptions: throw is an error" "compiled"
elif grep -q "exception" <<<"$out"; then ok "-fno-exceptions: throw is an error"
else bad "-fno-exceptions: throw is an error" "$(head -3 <<<"$out" | tr '\n' ' ')"; fi
check "-fno-exceptions -fexceptions: the last one wins" \
  sh -c "'$nfcxx' -fno-exceptions -fexceptions '$tmp/src/throw.cpp' -o '$tmp/exc' && '$tmp/exc'"
# options that change the layout of data or the language, on both back ends: the same values as g++, in a C++ and in a C source
cat > "$tmp/src/layout.cpp" <<'EOC'
#include <cstddef>
#include <cstdio>
#include <string>
enum A { a1, a2 }; enum B { b1 = 300 }; enum C { c1 = -1 }; enum D : int { d1 };
struct S { char c; int i; double d; short s; }; struct V { virtual ~V() {} char c; long l; }; struct M { A a; B b; char c; };
struct F { int f : 3; int g : 5; };
template <class T> struct is_char { static const int v = 0; }; template <> struct is_char<const char (&)[2]> { static const int v = 1; };
extern "C" int c_layout(void);
int main() {
  F f; f.f = 7; f.g = 31;
  std::printf("%zu %zu %zu %zu %zu %zu %zu %zu ", sizeof(A), sizeof(B), sizeof(C), sizeof(D), sizeof(S), offsetof(S, d), sizeof(V), sizeof(M));
  std::printf("%d %d %d %s %d\n", (int)f.f, (int)f.g, is_char<decltype(u8"a")>::v, std::string("lib").c_str(), c_layout());
}
EOC
cat > "$tmp/src/layout_c.c" <<'EOC'
enum A { a1, a2 }; struct S { char c; int i; double d; short s; }; struct F { int f : 3; };
int c_layout(void) { struct F f; f.f = 7; return sizeof(enum A) * 1000 + sizeof(struct S) * 10 + (f.f > 0); }
EOC
for o in -fshort-enums -fpack-struct -fpack-struct=2 -funsigned-bitfields -fno-char8_t "-fshort-enums -fno-short-enums"; do
  gcc ${o/-fno-char8_t/} -c "$tmp/src/layout_c.c" -o "$tmp/layout_c.o" && g++ -std=c++20 $o "$tmp/src/layout.cpp" "$tmp/layout_c.o" -o "$tmp/layout_g"
  want=$("$tmp/layout_g")
  out=$("$nfcxx" -std=c++20 $o "$tmp/src/layout.cpp" "$tmp/src/layout_c.c" -o "$tmp/layout" 2>&1) && got=$("$tmp/layout") || got="no program"
  if [ "$o" = -funsigned-bitfields ] && g++ --version 2>/dev/null | grep -qi clang; then
    # clang (macOS's g++) ignores this option with a warning: the C++ bit-fields are GCC's 7 and 31. The C source's value is left
    # out, because the gcc back end gives C files to that clang.
    want=${want/ -1 -1 / 7 31 }; want=${want% *}; got=${got% *}
  fi
  if [ "$got" = "$want" ]; then
    ok "$o: the values g++ gives"
  else bad "$o: the values g++ gives" "$got instead of $want $(head -3 <<<"$out")"; fi
  rm -f "$tmp/layout"
done
# options no back end implements (scripts/pathb-options.rb): the gcc back end refuses all of them; Path B refuses those that change the
# program, and warns once about the others, on both of its routes (the plan, and the body: NFCXX_BACKEND=pathb)
c10() { rm -f "$tmp/r.o"; out=$("$@" -c "$tmp/src/a.cpp" -o "$tmp/r.o" 2>&1); rc=$?; }
c10 env NFCXX_BACKEND=gcc "$nfcxx" -fno-such-option
if [ $rc != 0 ] && grep -q "no-such-option" <<<"$out"; then ok "gcc: an unknown option is refused"; else bad "gcc: an unknown option is refused" "rc $rc: $out"; fi
if [ "$NFCXX_BACKEND" = pathb ]; then
  for route in plan body; do
    if [ $route = plan ]; then r10=(env -u NFCXX_BACKEND "$nfcxx"); else r10=("$nfcxx"); fi
    for o in -fnon-call-exceptions -fshort-double; do
      c10 "${r10[@]}" $o
      if [ $rc = 2 ] && [ ! -e "$tmp/r.o" ] && grep -q -- "$o is not implemented on Path B" <<<"$out"; then ok "pathb ($route): $o is refused"
      else bad "pathb ($route): $o is refused" "rc $rc: $out"; fi
    done
    c10 "${r10[@]}" -fno-such-option --no-such-option
    if [ $rc = 0 ] && [ "$(grep -c "warning: unknown option .* ignored" <<<"$out")" = 2 ]; then ok "pathb ($route): one warning for each unknown option"
    else bad "pathb ($route): one warning for each unknown option" "rc $rc: $out"; fi
    c10 "${r10[@]}" -Qunused-arguments
    if [ $rc = 0 ] && grep -q "unknown option -Qunused-arguments ignored" <<<"$out"; then ok "pathb ($route): clang's -Q option is said to be unknown"
    else bad "pathb ($route): clang's -Q option is said to be unknown" "rc $rc: $out"; fi
    c10 "${r10[@]}" -fopenmp
    if [ "$(uname -s)" = Linux ]; then w=0; else w=1; fi   # compiled on Linux (tests/pathb-omp), a warning elsewhere
    if [ $rc = 0 ] && [ "$(grep -c "OpenMP pragmas have no effect" <<<"$out")" = $w ]; then ok "pathb ($route): -fopenmp ($w warnings)"
    else bad "pathb ($route): -fopenmp ($w warnings)" "rc $rc: $out"; fi
    printf 'int main() { return 0; }\n' > "$tmp/src/m10.cpp"; "${r10[@]}" -c "$tmp/src/m10.cpp" -o "$tmp/m10.o"
    if out=$("${r10[@]}" "$tmp/m10.o" -fopenmp -fno-exceptions -o "$tmp/m10" 2>&1) && [ -z "$out" ]; then ok "pathb ($route): a link of objects does not warn"
    else bad "pathb ($route): a link of objects does not warn" "$out"; fi
    printf '#include <climits>\nint main(int c, char **) { int x = INT_MAX; x += c; return x == INT_MIN ? 0 : 1; }\n' > "$tmp/src/ov.cpp"
    "${r10[@]}" "$tmp/src/ov.cpp" -o "$tmp/ov" && "$tmp/ov"; w10=$?
    "${r10[@]}" -ftrapv "$tmp/src/ov.cpp" -o "$tmp/ov" && { "$tmp/ov"; } 2>/dev/null; t10=$?
    if [ $w10 = 0 ] && [ $t10 = 134 ]; then ok "pathb ($route): -ftrapv aborts on overflow, which wraps without it"
    else bad "pathb ($route): -ftrapv aborts on overflow" "status $w10 without it, $t10 with it"; fi
    cat > "$tmp/src/pattern.cpp" <<'EOC'
#include <cstdio>
__attribute__((noinline)) void show(const void *p, int n) { for (int i = 0; i < n; i++) std::printf("%02x", ((const unsigned char *)p)[i]); }
int main() { int i; char b[5]; double *p; bool q; int v = 3; show(&i, 4); show(b, 5); show(&p, 8); show(&q, 1); show(&v, 4); }
EOC
    "${r10[@]}" -ftrivial-auto-var-init=pattern "$tmp/src/pattern.cpp" -o "$tmp/pattern" 2>/dev/null
    if [ "$("$tmp/pattern")" = fefefefefefefefefefefefefefefefefe0003000000 ]; then ok "pathb ($route): -ftrivial-auto-var-init=pattern"
    else bad "pathb ($route): -ftrivial-auto-var-init=pattern" "$("$tmp/pattern")"; fi
    if [ "$(uname -sm)" = "Linux x86_64" ] || [ "$(uname -sm)" = "Linux aarch64" ]; then
      # the stack protector: writes past a local array (fill is g++'s, so its size is not seen), in a plain and a variadic function
      cat > "$tmp/src/smash.cpp" <<'EOC'
#include <cstdlib>
extern "C" void fill(char *, int);
__attribute__((noinline)) int plain(int n) { char b[16]; fill(b, n); return b[3]; }
__attribute__((noinline)) int variadic(int n, ...) { char b[16]; fill(b, n); return b[3]; }
int main(int c, char **v) { int n = atoi(v[1]); return (c > 2 ? variadic(n, 1, 2.0) : plain(n)) == 65 ? 0 : 1; }
EOC
      printf 'extern "C" void fill(char *p, int n) { while (n-- > 0) p[n] = 65; }\n' > "$tmp/src/fill.cpp"; g++ -c "$tmp/src/fill.cpp" -o "$tmp/fill.o"
      for o in -fstack-protector -fstack-protector-strong -fstack-protector-all; do
        "${r10[@]}" $o "$tmp/src/smash.cpp" "$tmp/fill.o" -o "$tmp/smash" 2>"$tmp/smash.err"; s10=
        for a in "16" "16 v" "40" "40 v"; do e10=$( { "$tmp/smash" $a; } 2>&1 ); s10+="$? $(grep -c "stack smashing" <<<"$e10"),"; done
        if [ "$s10" = "0 0,0 0,134 1,134 1," ] && [ ! -s "$tmp/smash.err" ]; then ok "pathb ($route): $o stops an overflow"
        else bad "pathb ($route): $o stops an overflow" "$s10 $(head -3 "$tmp/smash.err")"; fi
      done
      # the frame: scalars below aggregates, aggregates below arrays, a character array on top; and spilled registers below all of
      # them, so an overflow that reaches the guard has changed no value the function still uses (the sum it prints on the way)
      cat > "$tmp/src/order.cpp" <<'EOC'
#include <cstdio>
#include <cstdlib>
extern "C" void fill(char *, int);
struct S { int a; char b[12]; };
__attribute__((noinline)) long id(long x) { asm volatile("" : "+r"(x)); return x; }
__attribute__((noinline)) long addr(void *p) { return id((long)p); }
__attribute__((noinline)) int order() {
  char b[16]; int arr[3]; S s; int g; void *p; alignas(32) char big[40];
  long lg = addr(&g), lp = addr(&p), ls = addr(&s), la = addr(arr), lb = addr(b);
  return lg < ls && lp < ls && ls < la && la < lb && addr(big) % 32 == 0;
}
__attribute__((noinline)) int live(int n, long a) {
  char b[16]; void *q; addr(&q);
  long x0 = id(a), x1 = id(a + 1), x2 = id(a + 2), x3 = id(a + 3), x4 = id(a + 4), x5 = id(a + 5), x6 = id(a + 6), x7 = id(a + 7),
       x8 = id(a + 8), x9 = id(a + 9), x10 = id(a + 10), x11 = id(a + 11), x12 = id(a + 12), x13 = id(a + 13);
  double d = (double)id(a) / 4;
  fill(b, n);
  std::printf("%d %ld %g\n", order(), x0 + 2 * x1 + 3 * x2 + 4 * x3 + 5 * x4 + 6 * x5 + 7 * x6 + 8 * x7 + 9 * x8 + 10 * x9 + 11 * x10
              + 12 * x11 + 13 * x12 + 14 * x13, d); std::fflush(stdout);
  return b[3];
}
int main(int, char **v) { return live(atoi(v[1]), 5) == 65 ? 0 : 1; }
EOC
      "${r10[@]}" -fstack-protector-strong "$tmp/src/order.cpp" "$tmp/fill.o" -o "$tmp/order" 2>"$tmp/order.err"; s10=
      for a in 16 40; do e10=$( { "$tmp/order" $a; } 2>&1 ); s10+="$? $(head -1 <<<"$e10"),"; done
      if [ "$s10" = "0 1 1435 1.25,134 1 1435 1.25," ]; then ok "pathb ($route): the stack protector's frame order"
      else bad "pathb ($route): the stack protector's frame order" "$s10 $(head -3 "$tmp/order.err")"; fi
      # -flto compiles the units again at the link: the guard must be in that code too
      printf 'extern "C" void fill(char *, int);\nvoid other(char *p, int n) { fill(p, n); }\n' > "$tmp/src/smash2.cpp"; rm -f "$tmp/smash" "$tmp/smash.o" "$tmp/smash2.o"
      "${r10[@]}" -flto -fstack-protector-strong -c "$tmp/src/smash.cpp" -o "$tmp/smash.o" && "${r10[@]}" -flto -fstack-protector-strong -c "$tmp/src/smash2.cpp" -o "$tmp/smash2.o" &&
        "${r10[@]}" -flto "$tmp/smash.o" "$tmp/smash2.o" "$tmp/fill.o" -o "$tmp/smash"
      e10=$( { "$tmp/smash" 40; } 2>&1 ); s10=$?
      if [ $s10 = 134 ] && grep -q "stack smashing" <<<"$e10"; then ok "pathb ($route): -flto keeps the stack protector"
      else bad "pathb ($route): -flto keeps the stack protector" "status $s10: $e10"; fi
      "${r10[@]}" -fstack-protector-all -fno-stack-protector -c "$tmp/src/smash.cpp" -o "$tmp/smash.o"
      if nm "$tmp/smash.o" | grep -q __stack_chk_fail; then bad "pathb ($route): -fno-stack-protector last" "guarded"; else ok "pathb ($route): -fno-stack-protector last"; fi
    fi
    c10 "${r10[@]}" -fno-plt -ffast-math -fno-stack-protector -fdiagnostics-color=always
    if [ $rc = 0 ] && [ -z "$out" ]; then ok "pathb ($route): hints are accepted silently"
    else bad "pathb ($route): hints are accepted silently" "rc $rc: $out"; fi
  done
fi

# 11. A quoted include resolves -I DIR before the host system directories, as GCC does. The source is outside
# DIR and includes "error.h", which /usr/include also provides (glibc). The -I copy must win: EXPECT 42, the
# same as host g++ (ifc_modules_templ.c in EDG's probe failed here when the -I came after --sys_include).
mkdir -p "$tmp/quote/inc" "$tmp/quote/src"
printf '#ifndef QUOTE_ERROR_H\n#define QUOTE_ERROR_H\ninline int quote_value(void) { return 42; }\n#endif\n' > "$tmp/quote/inc/error.h"
printf '#include "error.h"\nint main() { return quote_value(); }\n' > "$tmp/quote/src/quote_main.cpp"
g++ -I "$tmp/quote/inc" "$tmp/quote/src/quote_main.cpp" -o "$tmp/quote_gxx" && "$tmp/quote_gxx"; want=$?
[ "$want" -eq 42 ] || bad "quoted include: host g++ EXPECT 42" "got $want"
check "-I DIR wins over the host header for a quoted include" \
  "$nfcxx" -I "$tmp/quote/inc" -c "$tmp/quote/src/quote_main.cpp" -o "$tmp/quote.o"
if [ -x "$tmp/quote_gxx" ] && "$nfcxx" -I "$tmp/quote/inc" "$tmp/quote/src/quote_main.cpp" -o "$tmp/quote_nfcxx" 2>/dev/null; then
  "$tmp/quote_nfcxx"; got=$?
  [ "$got" -eq "$want" ] && ok "quoted include: nfcxx exit $got matches host g++" \
    || bad "quoted include: nfcxx matches host g++" "nfcxx $got, g++ $want"
else
  bad "quoted include: nfcxx links and runs" "compile or link failed"
fi

# 12. Intermediates: a compile and link leaves no .ii, .ti or .o in its directory; --keep-intermediates (NFCXX_KEEP_INTERMEDIATES=1) keeps
# the records in the directory the driver names on stderr. The sources use a template, so the prelinker writes records (in
# --instantiate=auto, NFCXX_INSTANTIATE=auto, the prelinker's mode; the default instantiates in each unit and has no records).
mkdir -p "$tmp/cwd" && printf 'template <class T> T twice(T x) { return x + x; }\n' > "$tmp/cwd/common.h"
printf '#include "common.h"\nint fx(int v) { return twice(v); }\n' > "$tmp/cwd/x.cpp"
printf 'int fx(int);\nint main() { return fx(2) == 4 ? 0 : 1; }\n' > "$tmp/cwd/main.cpp"
(cd "$tmp/cwd" && "$nfcxx" -o prog x.cpp main.cpp >/dev/null 2>&1 && ./prog); got=$?
if [ "$got" -eq 0 ] && [ -z "$(ls -A "$tmp/cwd" | grep -E '\.(ii|ti|o)$')" ]; then
  ok "compile and link leave no .ii, .ti or .o in the directory"
else
  bad "compile and link leave no .ii, .ti or .o in the directory" "exit $got, $(ls -A "$tmp/cwd" | tr '\n' ' ')"
fi
# the records are the EDG route's (the prelinker's .ti files): the gcc backend is named, so the check does not depend on the Path B harness
keep_msg=$(cd "$tmp/cwd" && NFCXX_BACKEND=gcc "$nfcxx" --instantiate=auto --keep-intermediates -o prog2 x.cpp main.cpp 2>&1 >/dev/null | grep 'intermediates kept in' | sed 's/.*kept in \([^ ]*\).*/\1/')
if [ -n "$keep_msg" ] && [ -f "$keep_msg/x.ti" ] && [ -z "$(ls -A "$tmp/cwd" | grep -E '\.(ii|ti|o)$')" ]; then
  ok "--keep-intermediates keeps the records in the named directory"
else
  bad "--keep-intermediates keeps the records" "named '$keep_msg'"
fi
[ -n "$keep_msg" ] && rm -rf "$keep_msg"
# the environment variables are the fallback of the same options
keep_msg=$(cd "$tmp/cwd" && NFCXX_BACKEND=gcc NFCXX_INSTANTIATE=auto NFCXX_KEEP_INTERMEDIATES=1 "$nfcxx" -o prog2 x.cpp main.cpp 2>&1 >/dev/null | grep 'intermediates kept in' | sed 's/.*kept in \([^ ]*\).*/\1/')
if [ -n "$keep_msg" ] && [ -f "$keep_msg/x.ti" ]; then ok "NFCXX_KEEP_INTERMEDIATES=1 and NFCXX_INSTANTIATE=auto still work"
else bad "NFCXX_KEEP_INTERMEDIATES=1 and NFCXX_INSTANTIATE=auto still work" "named '$keep_msg'"; fi
[ -n "$keep_msg" ] && rm -rf "$keep_msg"
check "--instantiate takes used or auto only" sh -c "! '$nfcxx' --instantiate=bogus -c '$tmp/cwd/x.cpp' -o '$tmp/cwd/bogus.o' 2>/dev/null"

# 13. -c recompile clears the records of the object it compiles. Link x.o alone (writes x.ii), compile y.o and link it
# alone (writes y.ii), recompile x.o, then link both: the stale x.ii must not make an instance assigned to two objects.
mkdir -p "$tmp/rec" && cp "$tmp/cwd/common.h" "$tmp/rec/"
printf '#include "common.h"\nint fy(int v) { return twice(v); }\n' > "$tmp/rec/y.cpp"
printf 'int fx(int);\nint main() { return fx(1) == 2 ? 0 : 1; }\n' > "$tmp/rec/mx.cpp"
printf 'int fy(int);\nint main() { return fy(2) == 4 ? 0 : 1; }\n' > "$tmp/rec/my.cpp"
cp "$tmp/cwd/x.cpp" "$tmp/cwd/main.cpp" "$tmp/rec/"
(cd "$tmp/rec" && "$nfcxx" -c x.cpp -o x.o && "$nfcxx" -o p1 x.o mx.cpp \
  && "$nfcxx" -c y.cpp -o y.o && "$nfcxx" -o p2 y.o my.cpp \
  && "$nfcxx" -c x.cpp -o x.o && "$nfcxx" -o p3 x.o y.o main.cpp) >"$tmp/rec.log" 2>&1
if [ $? -eq 0 ] && (cd "$tmp/rec" && ./p3); then
  ok "-c recompile clears the object's records (no instance assigned to two objects)"
else
  bad "-c recompile clears the object's records" "$(grep -m2 'prelinker: error' "$tmp/rec.log")"
fi

# 14. A link leaves no records beside its objects. Link x.o alone and y.o alone (each assigns twice<int> to its object),
# then link both without recompiling either: the earlier links' assignments must not make an instance assigned to two objects.
mkdir -p "$tmp/rel" && cp "$tmp/rec/common.h" "$tmp/rec/y.cpp" "$tmp/rec/x.cpp" "$tmp/rec/mx.cpp" "$tmp/rec/my.cpp" "$tmp/rel/"
printf 'int fx(int);\nint fy(int);\nint main() { return fx(2) == 4 && fy(2) == 4 ? 0 : 1; }\n' > "$tmp/rel/main.cpp"
(cd "$tmp/rel" && "$nfcxx" -c x.cpp -o x.o && "$nfcxx" -o p1 x.o mx.cpp && ./p1 \
  && "$nfcxx" -c y.cpp -o y.o && "$nfcxx" -o p2 y.o my.cpp && ./p2 \
  && "$nfcxx" -o p3 x.o y.o main.cpp && ./p3) >"$tmp/rel.log" 2>&1
if [ $? -eq 0 ]; then
  ok "link of objects that earlier links used (no recompile) has no instance assigned to two objects"
else
  bad "link of objects that earlier links used (no recompile)" "$(grep -m2 'prelinker: error' "$tmp/rel.log")"
  echo "--- test 14 log (tail of all three builds' stdout and stderr) ---"; tail -40 "$tmp/rel.log"; echo "---"
  # the twice<int> symbol in each object of the final link (nm -m on Mach-O shows weak and strong marks too)
  nm_cmd="nm"; [ "$(uname -s)" != Darwin ] || nm_cmd="nm -m"
  for o in x.o y.o; do echo "--- test 14 $o:"; (cd "$tmp/rel" && $nm_cmd "$o" 2>&1 | grep -i twice); done
  echo "--- test 14 files in $tmp/rel:"; ls -la "$tmp/rel"
fi

# 15. NFCXX_CACHE (docs/notes/cxx-driver.md): a -c compile is kept, and a later identical compile takes the copy. In
# NFCXX_INSTANTIATE=auto the template instance comes from the prelinker's records, so the restored .ti must come back with the
# object for the link to find it (the default mode has no records: its object holds the instance);
# a changed header is compiled again, and reverting it takes the first copy.
c15=$tmp/cache15; mkdir -p "$c15/o"
printf '#define BIAS 1\ntemplate <class T> T twice(T x) { return x + x; }\n' > "$c15/tpl.h"
printf '#include "tpl.h"\nint run_tpl(void) { return twice(20) + BIAS; }\n' > "$c15/tpl.cpp"
printf 'int run_tpl(void);\nint main(void) { return run_tpl() - 41; }\n' > "$c15/main.cpp"
export NFCXX_CACHE=$c15/cache NFCXX_INSTANTIATE=auto
c15_entries() { ls "$c15/cache/objects" 2>/dev/null | wc -l | tr -d ' '; }
check "cache: a compile is stored" "$nfcxx" -c -I "$c15" "$c15/tpl.cpp" -o "$c15/o/tpl.o"
c15_ti="test -f '$c15/o/tpl.ti'"; [ "$NFCXX_BACKEND" = gcc ] || c15_ti=true   # Path B has no records: its object holds the instance
check "cache: a restored object links with its records" sh -c "
  rm -f '$c15/o/tpl.o' '$c15/o/tpl.ti' '$c15/o/tpl.ii' &&
  '$nfcxx' -c -I '$c15' '$c15/tpl.cpp' -o '$c15/o/tpl.o' && $c15_ti &&
  env -u NFCXX_CACHE '$nfcxx' -c '$c15/main.cpp' -o '$c15/o/main.o' &&'$nfcxx' '$c15/o/main.o' '$c15/o/tpl.o' -o '$c15/prog' && '$c15/prog'"
[ "$(c15_entries)" = 1 ] && ok "cache: one entry for one compile" || bad "cache: one entry for one compile" "$(c15_entries) entries"
printf '#define BIAS 2\ntemplate <class T> T twice(T x) { return x + x; }\n' > "$c15/tpl.h"
check "cache: a changed header is compiled again" "$nfcxx" -c -I "$c15" "$c15/tpl.cpp" -o "$c15/o/tpl.o"
[ "$(c15_entries)" = 2 ] && ok "cache: changed header gives a second entry" || bad "cache: changed header gives a second entry" "$(c15_entries) entries"
printf '#define BIAS 1\ntemplate <class T> T twice(T x) { return x + x; }\n' > "$c15/tpl.h"
check "cache: reverting the header takes the first copy" "$nfcxx" -c -I "$c15" "$c15/tpl.cpp" -o "$c15/o/tpl.o"
[ "$(c15_entries)" = 2 ] && ok "cache: reverted header adds no entry" || bad "cache: reverted header adds no entry" "$(c15_entries) entries"
# NFCXX_TRACE: the trace is no part of the key, and the driver's pending-trace file is made per run (its name carries the pid), so a
# traced compile of the same source takes the entry, and a second traced compile adds none.
c15_traced() { NFCXX_TRACE="$c15/trace.json" "$nfcxx" -c -I "$c15" "$c15/tpl.cpp" -o "$c15/o/tpl.o"; }
check "cache: a traced compile is taken from the cache" c15_traced
[ "$(c15_entries)" = 2 ] && ok "cache: a traced compile adds no entry" || bad "cache: a traced compile adds no entry" "$(c15_entries) entries"
check "cache: a second traced compile is taken from the cache" c15_traced
[ "$(c15_entries)" = 2 ] && ok "cache: a second traced compile adds no entry" || bad "cache: a second traced compile adds no entry" "$(c15_entries) entries"
# NFCXX_CACHE_LOG: each lookup appends its key and hit or miss. The log is no part of the key, so a logged hit keeps its entry.
export NFCXX_CACHE_LOG=$c15/log; : > "$c15/log"
check "cache log: a hit is logged with its key" sh -c "
  '$nfcxx' -c -I '$c15' '$c15/tpl.cpp' -o '$c15/o/tpl.o' && grep -q '^key ' '$c15/log' && grep -qx hit '$c15/log' && ! grep -qx miss '$c15/log'"
printf '#define BIAS 3\ntemplate <class T> T twice(T x) { return x + x; }\n' > "$c15/tpl.h"
check "cache log: a changed header is logged as a miss" sh -c "
  '$nfcxx' -c -I '$c15' '$c15/tpl.cpp' -o '$c15/o/tpl.o' && grep -qx miss '$c15/log'"
# Parallel compiles share the log: each lookup is one whole block, so four lookups give four blocks, keys and states.
rm -f "$c15/plog"
for i in 1 2 3 4; do NFCXX_CACHE_LOG=$c15/plog "$nfcxx" -c -I "$c15" "$c15/tpl.cpp" -o "$c15/o/p$i.o" >/dev/null 2>&1 & done
wait
n=$(grep -c '^== ' "$c15/plog"); k=$(grep -c '^key ' "$c15/plog"); s=$(grep -cx -e hit -e miss "$c15/plog")
[ "$n" = 4 ] && [ "$k" = 4 ] && [ "$s" = 4 ] && ok "cache log: parallel compiles keep whole blocks" \
  || bad "cache log: parallel compiles keep whole blocks" "$n blocks, $k keys, $s states"
unset NFCXX_CACHE_LOG NFCXX_CACHE NFCXX_INSTANTIATE
# 15b. The same cache and log as options (no environment): --cache=DIR, --cache-log=FILE; the option is no part of the key (a
# second directory name gives the same key), and it wins over the variable.
rm -rf "$c15/cache" "$c15/log" "$c15/o"; mkdir -p "$c15/o"
printf '#define BIAS 1\ntemplate <class T> T twice(T x) { return x + x; }\n' > "$c15/tpl.h"
check "cache flag: a compile is stored" "$nfcxx" --cache="$c15/cache" --cache-log="$c15/log" --instantiate=auto -c -I "$c15" "$c15/tpl.cpp" -o "$c15/o/tpl.o"
check "cache flag: the second compile is a hit, and its object links" sh -c "
  rm -f '$c15/o/tpl.o' '$c15/o/tpl.ti' '$c15/o/tpl.ii' &&
  '$nfcxx' --cache='$c15/cache' --cache-log='$c15/log' --instantiate=auto -c -I '$c15' '$c15/tpl.cpp' -o '$c15/o/tpl.o' && grep -qx hit '$c15/log' &&
  '$nfcxx' --instantiate=auto -c '$c15/main.cpp' -o '$c15/o/main.o' && '$nfcxx' --instantiate=auto '$c15/o/main.o' '$c15/o/tpl.o' -o '$c15/prog' && '$c15/prog'"
[ "$(c15_entries)" = 1 ] && ok "cache flag: one entry" || bad "cache flag: one entry" "$(c15_entries) entries"
check "cache flag: --cache wins over NFCXX_CACHE" sh -c "
  NFCXX_CACHE='$c15/other' '$nfcxx' --cache='$c15/cache' --instantiate=auto -c -I '$c15' '$c15/tpl.cpp' -o '$c15/o/tpl.o' && ! test -d '$c15/other'"

# 16. Option flags that were environment variables: each is accepted, and a bad value is refused. (The variables still work.)
f16=$tmp/f16; mkdir -p "$f16"; printf 'int main() { return 0; }\n' > "$f16/m.cpp"
check "flags: --eh-unwind --no-eh-shim --ir-opt=off build and run" sh -c "'$nfcxx' --eh-unwind --no-eh-shim --ir-opt=off '$f16/m.cpp' -o '$f16/m' && '$f16/m'"
check "flags: --no-eh-unwind after --eh-unwind" "$nfcxx" --eh-unwind --no-eh-unwind -c "$f16/m.cpp" -o "$f16/m.o"
check "flags: --time-log writes one line per stage" sh -c "
  '$nfcxx' --time-log='$f16/tl' '$f16/m.cpp' -o '$f16/m2' && test -s '$f16/tl' && awk -F'\t' 'NF != 4 { bad = 1 } END { exit bad }' '$f16/tl'"
check "flags: --promote-slots=bogus is refused" sh -c "! '$nfcxx' --promote-slots=bogus -c '$f16/m.cpp' -o '$f16/b.o' 2>/dev/null"
check "flags: --unroll=off --struct-slots=off --promote-slots=off are accepted" "$nfcxx" --unroll=off --struct-slots=off --promote-slots=off -c "$f16/m.cpp" -o "$f16/c.o"
# -fuse-ld=NAME is taken up only when ld.NAME is on PATH (macOS has none of them), so name one this host has.
f16ld=""; for n in bfd lld gold mold; do command -v "ld.$n" >/dev/null 2>&1 && { f16ld=$n; break; }; done
if [ -n "$f16ld" ]; then
  check "flags: -fuse-ld=$f16ld links (the linker is named)" sh -c "'$nfcxx' -fuse-ld=$f16ld '$f16/m.cpp' -o '$f16/m3' && '$f16/m3'"
else
  echo "skip flags: -fuse-ld=NAME (no ld.bfd, ld.lld, ld.gold or ld.mold on PATH)"
fi

# nfld is this repository's (gcc has no such name): both ways to ask for it, a shared library, and a link that nfld leaves to the
# system's linker, which NFLD_FALLBACK_LOG tells
if [ "$(uname -sm)" = "Linux x86_64" ]; then
  : > "$f16/nfld.log"
  check "flags: -fuse-ld=nfld, NFCXX_LD=nfld" sh -c "export NFLD_FALLBACK_LOG='$f16/nfld.log'
    '$nfcxx' -fuse-ld=nfld '$f16/m.cpp' -o '$f16/m4' && '$f16/m4' && NFCXX_LD=nfld '$nfcxx' --backend=gcc '$f16/m.cpp' -o '$f16/m5' && '$f16/m5' &&
    NFCXX_LD=nfld '$nfcxx' --backend=gcc -shared -fPIC '$f16/m.cpp' -o '$f16/m.so' && test ! -s '$f16/nfld.log'"
  check "flags: NFCXX_LD=nfld falls back" sh -c "NFLD_FALLBACK_LOG='$f16/nfld.log' NFCXX_LD=nfld '$nfcxx' '$f16/m.cpp' -Wl,--accept-unknown-input-arch -o '$f16/m6' && '$f16/m6' &&
    grep -q 'accept-unknown-input-arch' '$f16/nfld.log'"
fi
# no linker named: nfld's native build, and the system's linker when that build is not fresh and for what nfld leaves (the log
# says which of the two reasons); system is the host compiler's own, which the log never sees
if [ "$(uname -s)" = Linux ]; then   # the option is GNU ld's; nfld is no linker for macOS programs
: > "$f16/default.log"
check "flags: no linker named, an option that nfld leaves" sh -c "NFLD_FALLBACK_LOG='$f16/default.log' '$nfcxx' '$f16/m.cpp' -Wl,--accept-unknown-input-arch -o '$f16/m7' && '$f16/m7' &&
  grep -q 'accept-unknown-input-arch\|the native build of nfld is missing or stale' '$f16/default.log'"
fi
: > "$f16/system.log"
check "flags: -fuse-ld=system, NFCXX_LD=system" sh -c "export NFLD_FALLBACK_LOG='$f16/system.log'
  '$nfcxx' -fuse-ld=system '$f16/m.cpp' -o '$f16/m8' && '$f16/m8' && NFCXX_LD=system '$nfcxx' --backend=gcc '$f16/m.cpp' -o '$f16/m9' && '$f16/m9' &&
  '$nfcxx' -fuse-ld=nfld -fuse-ld=system -shared -fPIC '$f16/m.cpp' -o '$f16/m2.so' && test ! -s '$f16/system.log'"

# 17. An option that ends like a source is an option: a directory named NAME.c, the output NAME.cpp.
f17=$tmp/f17; mkdir -p "$f17/inc.c"; printf '#define VALUE 0\n' > "$f17/inc.c/value.h"
printf '#include "value.h"\nint main() { return VALUE; }\n' > "$f17/m.cpp"; printf '#include "value.h"\nint main(void) { return VALUE; }\n' > "$f17/m.c"
check "options: -IDIR.c is no source (C++)" sh -c "'$nfcxx' -I'$f17/inc.c' '$f17/m.cpp' -o '$f17/m' && '$f17/m'"
check "options: -IDIR.c is no source (C)" sh -c "'$nfcxx' -I'$f17/inc.c' '$f17/m.c' -o '$f17/mc' && '$f17/mc'"

# 18. Path B's program is one for this machine: the macros that say which, and the sign of plain char, at run time and in a constant
# expression, are the host compiler's; -fsigned-char and -funsigned-char change both. So is the sign of wchar_t. (stat: its symbol on macOS depends on the macros)
if [ "$NFCXX_BACKEND" = pathb ]; then
  cat > "$tmp/src/host.cpp" <<'EOC'
#include <climits>
#include <cstdio>
#include <cwchar>
#include <limits>
#include <sys/stat.h>
static const char table[2] = {(char)200, 'a'};
template <class T> bool negative(T x) { return x < 0; }
int main(int argc, char **) {
#ifdef __x86_64__
  std::printf("x86_64 ");
#endif
#ifdef __SSE2__
  std::printf("sse2 ");
#endif
#ifdef __aarch64__
  std::printf("aarch64 ");
#endif
#ifdef __arm64__
  std::printf("arm64 ");
#endif
#ifdef __CHAR_UNSIGNED__
  std::printf("char_unsigned ");
#endif
  volatile char v = (char)(199 + argc); constexpr char k = (char)200; struct { char c : 8; } s; s.c = v;
  std::printf("%d %d %d %d %d %d ", v, k, s.c, table[0], CHAR_MIN, std::numeric_limits<char>::is_signed);
  std::printf("%d %d %d %.1f ", v / 3, v >> 1, negative((char)v), (double)v);
  volatile wchar_t w = (wchar_t)-argc; constexpr wchar_t kw = (wchar_t)-1; constexpr __WCHAR_TYPE__ same = L'\xffffffff';
  std::printf("%d %d %d %.1f %lld ", w < 0, kw < 0, L'\xffffffff' < 0, (double)w, (long long)w);
  std::printf("%d %lld %lld %d ", std::numeric_limits<wchar_t>::is_signed, (long long)WCHAR_MIN, (long long)WCHAR_MAX, same < 0);
  struct stat st; std::printf("%d\n", stat("/", &st) == 0 && S_ISDIR(st.st_mode));
}
EOC
  for o in "" -fsigned-char -funsigned-char; do
    want=$(c++ -std=c++17 -w $o "$tmp/src/host.cpp" -o "$tmp/hostc" && "$tmp/hostc")
    out=$("$nfcxx" -std=c++17 $o "$tmp/src/host.cpp" -o "$tmp/host" 2>&1); got=$("$tmp/host")
    if [ -n "$want" ] && [ "$got" = "$want" ] && ! grep -q "unknown option" <<<"$out"; then ok "pathb: the host's macros and plain char ${o:-by default} ($got)"
    else bad "pathb: the host's macros and plain char ${o:-by default}" "got $got, want $want; $out"; fi
    rm -f "$tmp/host" "$tmp/hostc"
  done
fi

# 19. va_arg of a long double: from registers and from the stack, through a va_list that is copied or passed on
if [ "$NFCXX_BACKEND" = pathb ] && [ "$(uname -s)" = Linux ]; then
  cat > "$tmp/src/va1.cpp" <<'EOC'
#include <cstdarg>
static void take(va_list a, long double *p) { *p = va_arg(a, long double); }
int sum(int n, ...) {
  va_list a, b; va_start(a, n); long double s = 0; int i;
  for (i = 0; i < n / 2; i++) s += va_arg(a, long double) * (i + 1);
  va_copy(b, a);
  for (; i < n; i++) s += va_arg(a, long double) * (i + 1);
  long double x; take(b, &x); va_end(a); va_end(b);
  return (int)(s * 10 + x);
}
int mixed(int n, ...) {
  va_list a; va_start(a, n); long s = 0;
  while (n--) { s = s * 3 + va_arg(a, int); s += (long)va_arg(a, long double); s += (long)va_arg(a, double); }
  va_end(a); return (int)s;
}
EOC
  cat > "$tmp/src/va2.cpp" <<'EOC'
#include <cstdio>
int sum(int n, ...); int mixed(int n, ...);
int main() {
  int a = sum(4, 1.0L, 2.0L, 3.0L, 4.0L), b = sum(11, 1.0L, 2.0L, 3.0L, 4.0L, 5.0L, 6.0L, 7.0L, 8.0L, 9.0L, 10.0L, 11.0L);
  std::printf("%d %d %d\n", a, b, mixed(5, 1, 2.0L, 3.0, 4, 5.0L, 6.0, 7, 8.0L, 9.0, 10, 11.0L, 12.0, 13, 14.0L, 15.0));
}
EOC
  want=$(g++ "$tmp/src/va1.cpp" "$tmp/src/va2.cpp" -o "$tmp/vac" && "$tmp/vac")
  out=$("$nfcxx" -O2 "$tmp/src/va1.cpp" "$tmp/src/va2.cpp" -o "$tmp/va" 2>&1); got=$("$tmp/va")
  if [ -n "$want" ] && [ "$got" = "$want" ]; then ok "pathb: va_arg of a long double ($got)"; else bad "pathb: va_arg of a long double" "got $got, want $want; $out"; fi
fi

# 20. thread_local variables of another unit, between objects of Path B and of the host's compiler. macOS: the unit that defines the
# variable has its wrapper _ZTW, which clang calls by a convention that keeps the registers. Linux: a weak _ZTH
if [ "$NFCXX_BACKEND" = pathb ]; then
  cat > "$tmp/src/tl.h" <<'EOC'
#include <cmath>
#include <cstdio>
#include <thread>
struct M { int v; M(); ~M(); };
extern thread_local int plain; extern thread_local M made; extern __thread int c; extern __thread int arr[4]; extern thread_local int &ref;
extern thread_local double dyn; namespace n { extern thread_local int in; }
struct S { static thread_local int m; static thread_local M d; };
template <class T> struct T1 { static thread_local T t; };
template <class T> thread_local T T1<T>::t = T(5);
inline thread_local M inl;
inline thread_local int inz = 3;
int sum2(); int bump();
EOC
  cat > "$tmp/src/tl1.cpp" <<'EOC'
#include "tl.h"
static thread_local int own = 2; static thread_local M ownm;
int sum1() { return plain + made.v + c + arr[2] + ref + n::in + S::m + S::d.v + T1<int>::t + T1<long>::t + inl.v + inz + own + ownm.v; }
__attribute__((noinline)) double regs(double a, double b, double d, double e, int f, int g, int h, long i, long j) {
  double s = a * b + d * e, r = a - e, q = b / (d + 1), u = std::fabs(a) + 2; long k = i * j + f, m = i - g, o = j ^ h;
  double z = dyn; plain++; double y = dyn;
  return s + r * 3 + q * 5 + u * 7 + z + y + a + b + d + e + k + m * 2 + o * 3 + f + g + h + i + j; }
int main() {
  std::printf("%.6f ", regs(1.5, 2.5, 3.5, 4.5, 1, 2, 3, 4, 5));
  ref += 10; T1<int>::t++; inl.v++; inz++; S::m++; c++; arr[2] = 6; int a = sum1(), b = sum2(), x = 0, y = 0;
  std::thread([&] { x = sum1(); y = sum2(); }).join();
  std::printf("%d %d %d %d %d\n", a, b, x, y, bump()); }
EOC
  cat > "$tmp/src/tl2.cpp" <<'EOC'
#include "tl.h"
M::M() : v(7) {} M::~M() {}
double make() { double a = std::sin(1.0), b = std::cos(2.0); return std::pow(a, b) * 3 + 14; }
thread_local double dyn = make(); thread_local int plain = 4; thread_local M made; __thread int c = 9; __thread int arr[4] = {1, 2, 3, 4};
static thread_local int base = 20; thread_local int &ref = base; namespace n { thread_local int in = made.v * 2; }
thread_local int S::m; thread_local M S::d;
int sum2() { return plain + made.v + c + arr[2] + ref + n::in + S::m + S::d.v + T1<int>::t + T1<long>::t + inl.v + inz; }
int bump() { return ++plain + ++n::in; }
EOC
  out=
  for o in -O0 -O2; do for f in tl1 tl2; do
    c++ -std=c++17 $o -c "$tmp/src/$f.cpp" -o "$tmp/$f$o.c.o"; out+=$("$nfcxx" -std=c++17 $o -c "$tmp/src/$f.cpp" -o "$tmp/$f$o.p.o" 2>&1); done; done
  want=$(c++ "$tmp/tl1-O0.c.o" "$tmp/tl2-O0.c.o" -pthread -o "$tmp/tl" && "$tmp/tl")
  [ "$(uname -s)" = Darwin ] && "$nfcxx" -std=c++17 -O2 -fno-asynchronous-unwind-tables -c "$tmp/src/tl2.cpp" -o "$tmp/tl2-O2.p.o"
  for o in -O0 -O2; do for p in p.p p.c c.p; do
    rm -f "$tmp/tl"; got=$({ "$nfcxx" "$tmp/tl1$o.${p%.*}.o" "$tmp/tl2$o.${p#*.}.o" -pthread -o "$tmp/tl" && "$tmp/tl"; } 2>&1)
    if [ -n "$want" ] && [ "$got" = "$want" ]; then ok "pathb: thread_local of another unit, $p $o"; else bad "pathb: thread_local of another unit, $p $o" "got $got, want $want; $out"; fi
  done; done
fi

# 21. long double is the host compiler's: limits, literals and constants to the last bit, <cmath>, <complex>, streams, to_chars (x86-64: x87's
# format; arm64 Linux: binary128; arm64 macOS: double's). And between the objects of the two compilers: variadic functions with long doubles, and ones that
# return a class (arm64: the result object's address is in x8, and no argument register is free for it)
if [ "$NFCXX_BACKEND" = pathb ]; then
  cat > "$tmp/src/ld.cpp" <<'EOC'
#include <charconv>
#include <cmath>
#include <complex>
#include <cstdio>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <string>
constexpr long double third = 1.0L / 3;
static long double tab[] = {0.1L, 1e4000L, 3.6e-4931L, -0.0L, third * third, 1.0L, 0x1.8p-3L, 123456789012345678901234567890.L};
static_assert(third * 3 == 1.0L);
template <class T> void limits() {
  using L = std::numeric_limits<T>;
  std::printf("%d %d %d %d %d %d ", L::digits, L::digits10, L::max_digits10, L::max_exponent, L::min_exponent, L::max_exponent10);
  std::printf("%La %La %La %La\n", (long double)L::epsilon(), (long double)L::max(), (long double)L::min(), (long double)L::denorm_min());
}
long double add(long double a, double b, int c, long double d) { return a * b + c - d; }
int main(int argc, char **) {
  limits<long double>(); limits<double>(); for (long double x : tab) std::printf("%La %.40Lg\n", x, x);
  long double n = argc; std::printf("%La %La %La %La\n", n / 3, std::sqrt(n + 1), std::sin(n), add(0.1L, 2.5, 3, 0.7L));
  long double (*volatile p)(long double, double, int, long double) = add;
  std::printf("%d %d %d %La\n", __LDBL_MANT_DIG__, __DECIMAL_DIG__, (int)alignof(long double), p(1.1L, 2, 3, 4));
  std::ostringstream s; s << std::setprecision(36) << 0.1L << " " << std::to_string(2.5L) << " " << std::to_string(1.5); std::puts(s.str().c_str());
  long double r; std::istringstream("3.14159265358979323846264338327950288") >> r; std::printf("%La %La\n", r, std::stold("1e-300"));
  std::complex<long double> z(1.5L * n, -2.5L); z *= z; z /= std::complex<long double>(0.3L, n);   // n: gcc folds a division more exactly
  std::printf("%La %La %La\n", z.real(), z.imag(), std::abs(z));
  std::printf("%lld %llu %.17g %d\n", (long long)(n * 1e18L), (unsigned long long)(n * 1.8e19L), (double)0.1L, 0.1L == (long double)0.1);
  volatile long double nan = std::numeric_limits<long double>::quiet_NaN(), inf = std::numeric_limits<long double>::infinity();
  std::printf("%d %d %Lf %d\n", nan != nan, (int)std::isinf(inf), inf, (int)std::signbit(-0.0L));
  char b[64]; auto e = std::to_chars(b, b + 64, 0.1L); *e.ptr = 0; std::puts(b);
}
EOC
  # Without <iostream>: nothing else in the link names the functions of libgcc.a that the complex runtime calls
  printf '#include <complex>\n#include <cstdio>\nint main(int n, char **) { std::complex<long double> z(1.5L * n, -2.5L); z *= z; z /= std::complex<long double>(0.5L, n); std::printf("%%.6Lf %%.6Lf\\n", z.real(), z.imag()); }\n' > "$tmp/src/cx.cpp"
  out=$("$nfcxx" -std=c++17 -O2 "$tmp/src/cx.cpp" -o "$tmp/cx" 2>&1 && "$tmp/cx")
  if [ "$out" = "-7.600000 0.200000" ]; then ok "pathb: complex long double without <iostream>"; else bad "pathb: complex long double without <iostream>" "$out"; fi
  want=$(c++ -w -std=c++17 -O1 "$tmp/src/ld.cpp" -o "$tmp/ldc" && "$tmp/ldc")
  for o in -O0 -O2; do
    out=$("$nfcxx" -std=c++17 $o "$tmp/src/ld.cpp" -o "$tmp/ldp" 2>&1); got=$("$tmp/ldp")
    if [ -n "$want" ] && [ "$got" = "$want" ]; then ok "pathb: long double is the host compiler's $o"; else bad "pathb: long double is the host compiler's $o" "$(diff <(echo "$want") <(echo "$got") | head -5) $out"; fi
    rm -f "$tmp/ldp"
  done
fi
if [ "$NFCXX_BACKEND" = pathb ]; then
  cat > "$tmp/src/vr.h" <<'EOC'
#include <cstdarg>
#include <string>
struct Big { long v[3]; };
struct Self { long x; Self *self; Self() : self(this) {} Self(const Self &o) : x(o.x), self(this) {} ~Self() {} };
std::string cat(int n, ...);
Big nine(int, int, int, int, int, int, int, int, int);
Self mk(double x, ...);
double sums();
EOC
  cat > "$tmp/src/vr1.cpp" <<'EOC'
#include "vr.h"
std::string cat(int n, ...) { va_list a; va_start(a, n); std::string s; while (n--) s += va_arg(a, const char *); va_end(a); return s; }
Big nine(int a, int b, int c, int d, int e, int f, int g, int h, int i) { Big r; r.v[0] = a + b + c + d + e + f + g + h; r.v[1] = i; r.v[2] = h; return r; }
Self mk(double x, ...) { va_list a; va_start(a, x); Self r; r.x = (long)(va_arg(a, double) + x); r.x = r.x * 10 + va_arg(a, int); va_end(a); return r; }
static long double vs(int n, va_list a) { long double s = 0; while (n--) s += va_arg(a, long double); return s; }
static double sum(int n, ...) { va_list a; va_start(a, n); long double s = vs(n, a); va_end(a); return (double)s; }
template <class T> T sumt(int n, ...) { va_list a; va_start(a, n); long double s = vs(n, a); va_end(a); return (T)s; }
double sums() { return sum(3, 1.5L, 2.5L, 4.0L) + sumt<double>(10, 1.L, 2.L, 3.L, 4.L, 5.L, 6.L, 7.L, 8.L, 9.L, 10.L) + sumt<float>(1, 0.5L); }
EOC
  cat > "$tmp/src/vr2.cpp" <<'EOC'
#include <cstdio>
#include "vr.h"
int main() {
  std::string s = cat(3, "ab", "cdefghijklmnopqrstuvwxyz", "0"), t = cat(9, "1", "2", "3", "4", "5", "6", "7", "8", "9"), u = cat(1, "x");
  Big b = nine(1, 2, 3, 4, 5, 6, 7, 8, 9); Self m = mk(1.0, 2.0, 4);
  std::printf("%s %s %s %ld %ld %ld %ld %d %g\n", s.c_str(), t.c_str(), u.c_str(), b.v[0], b.v[1], b.v[2], m.x, m.self == &m, sums());
}
EOC
  out=; for f in vr1 vr2; do c++ -std=c++17 -c "$tmp/src/$f.cpp" -o "$tmp/$f.c.o"; out+=$("$nfcxx" -std=c++17 -O2 -c "$tmp/src/$f.cpp" -o "$tmp/$f.p.o" 2>&1); done
  want=$(c++ "$tmp/vr1.c.o" "$tmp/vr2.c.o" -o "$tmp/vr" && "$tmp/vr")
  for p in p.p p.c c.p; do
    rm -f "$tmp/vr"; got=$({ "$nfcxx" "$tmp/vr1.${p%.*}.o" "$tmp/vr2.${p#*.}.o" -o "$tmp/vr" && "$tmp/vr"; } 2>&1)
    if [ -n "$want" ] && [ "$got" = "$want" ]; then ok "pathb: a variadic function that returns a class, $p"; else bad "pathb: a variadic function that returns a class, $p" "got $got, want $want; $out"; fi
  done
fi

# 22. The code for an Intel Mac, on an arm64 one (Rosetta): thread_local variables between units of Path B and of clang, whose callers
# expect most registers to be kept (20). Without headers, which are arm64's here
if [ "$NFCXX_BACKEND" = pathb ] && [ "$(uname -s)-$(uname -m)" = Darwin-arm64 ] && arch -x86_64 /usr/bin/true 2>/dev/null; then
  cat > "$tmp/src/in1.cpp" <<'EOC'
struct M { int v; M(); ~M(); }; M::M() : v(7) {} M::~M() {}
thread_local int plain = 4; thread_local M made; __thread int c = 9; static thread_local int base = 20; thread_local int &ref = base;
inline int twice(int x) { static int calls; return calls++ + x * 2; }
int started; static struct Start { Start() { started = 5; } } start;
int g(int a, int b) { return made.v + plain + ref + a * b + twice(a); }
EOC
  cat > "$tmp/src/in2.cpp" <<'EOC'
extern "C" int printf(const char *, ...);
struct M { int v; M(); ~M(); };
extern thread_local int plain; extern thread_local M made; extern __thread int c; extern thread_local int &ref; extern int started; int g(int, int);
__attribute__((noinline)) int mix(int a, int b, int d, int e, int f, int h) {
  int s = plain + made.v + c + ref; return s + a + b * 2 + d * 3 + e * 4 + f * 5 + h * 6; }
int main() { printf("%d %d %d\n", mix(1, 2, 3, 4, 5, 6), g(3, 4), started); }
EOC
  for as in qbe-as gas; do for o in -O0 -O2; do
    out=; for f in in1 in2; do
      clang++ -arch x86_64 -std=c++17 $o -c "$tmp/src/$f.cpp" -o "$tmp/$f.c.o"; rm -f "$tmp/$f.p.o"
      out+=$(PATHB_QBE_TARGET=amd64_apple NFCXX_PATHB_AS=$as scripts/pathb-cc.rb -std=c++17 $o "$tmp/src/$f.cpp" -o "$tmp/$f.p.o" 2>&1)
    done
    all=; for p in c.c p.p p.c c.p; do rm -f "$tmp/in"; all+="$(clang++ -arch x86_64 "$tmp/in1.${p%.*}.o" "$tmp/in2.${p#*.}.o" -o "$tmp/in" 2>&1 && arch -x86_64 "$tmp/in");"; done
    if [ "$all" = "131 49 5;131 49 5;131 49 5;131 49 5;" ]; then ok "pathb: an Intel Mac's code under Rosetta, $as $o"; else bad "pathb: an Intel Mac's code under Rosetta, $as $o" "$all $out"; fi
  done; done
fi

# 23. va_list and variadic functions with a long double, a parameter or the result, on arm64 (both hosts): the types and names of the host
# compiler (std::__va_list on Linux, char * on macOS), and its objects linked with Path B's
if [ "$NFCXX_BACKEND" = pathb ] && case $(uname -m) in arm64|aarch64) ;; *) false ;; esac; then
  cat > "$tmp/src/vl.h" <<'EOC'
#include <cstdarg>
#include <cstdio>
#include <string>
struct Self { long x; Self *self; Self() : self(this) {} Self(const Self &o) : x(o.x), self(this) {} ~Self() {} };
struct Hold { int a; va_list ap; int b; };
long double named(long double a, int n, ...);
long double ret(int n, ...);
int many(int a, double b, long double c, int d, int e, int f, int g, int h, int i, int j, double k, const char *fmt, ...);
long double qstack(long double a, long double b, long double c, long double d, long double e, long double f, long double g, long double h, long double i, int n, ...);
Self mk(long double s, ...);
Self mk1(long double s);
double sumv(int n, va_list ap);
double viaref(int n, va_list &ap);
double hold(int n, ...);
const char *text(char *b, const char *f, va_list ap);
struct V { virtual long double f(int n, ...); virtual double g(int n, va_list ap); };
V *getv();
extern long double (*fp)(int, ...);
extern "C" long double cfn(long double a, ...);
EOC
  cat > "$tmp/src/vl1.cpp" <<'EOC'
#include "vl.h"
long double named(long double a, int n, ...) { va_list ap; va_start(ap, n); while (n--) a = a * 2 + va_arg(ap, long double) + va_arg(ap, int); va_end(ap); return a; }
long double ret(int n, ...) { va_list ap, aq; va_start(ap, n); va_copy(aq, ap); long double s = 0; for (int i = 0; i < n; i++) s += va_arg(ap, double); for (int i = 0; i < n; i++) s = s * 3 + va_arg(aq, double); va_end(ap); return s; }
int many(int a, double b, long double c, int d, int e, int f, int g, int h, int i, int j, double k, const char *fmt, ...) {
  char buf[200]; va_list ap; va_start(ap, fmt); vsnprintf(buf, 200, fmt, ap); va_end(ap); std::printf("%d %g %Lg %d%d%d%d%d%d%d %g [%s]\n", a, b, c, d, e, f, g, h, i, j, k, buf); return 0; }
long double qstack(long double a, long double b, long double c, long double d, long double e, long double f, long double g, long double h, long double i, int n, ...) {
  long double s = a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + 8 * h + 9 * i; va_list ap; va_start(ap, n); while (n--) { s = s * 2 + va_arg(ap, double); s += va_arg(ap, long); s += va_arg(ap, long double); } va_end(ap); return s; }
Self mk(long double s, ...) { va_list ap; va_start(ap, s); Self r; r.x = (long)(s * 100 + va_arg(ap, long double) * 10) + va_arg(ap, int); va_end(ap); return r; }
double sumv(int n, va_list ap) { double s = 0; while (n--) s = s * 2 + va_arg(ap, double) + va_arg(ap, int); return s; }
double viaref(int n, va_list &ap) { double s = 0; while (n--) s = s * 2 + va_arg(ap, double) + va_arg(ap, int); return s; }
double hold(int n, ...) { Hold h; h.a = 1; h.b = 2; va_start(h.ap, n); double s = viaref(1, h.ap); s = s * 10 + sumv(n - 1, h.ap); va_end(h.ap); return s * 10 + h.a * h.b; }
const char *text(char *b, const char *f, va_list ap) { vsnprintf(b, 100, f, ap); return b; }
long double V::f(int n, ...) { va_list ap; va_start(ap, n); long double s = n; while (n--) s = s * 2 + va_arg(ap, long double); va_end(ap); return s; }
double V::g(int n, va_list ap) { return sumv(n, ap); }
static V v; V *getv() { return &v; }
long double (*fp)(int, ...) = ret;
extern "C" long double cfn(long double a, ...) { va_list ap; va_start(ap, a); long double r = a / va_arg(ap, long double); va_end(ap); return r; }
Self mk1(long double s) { Self r; r.x = (long)(s * 2); return r; }
EOC
  cat > "$tmp/src/vl2.cpp" <<'EOC'
#include "vl.h"
static double fw(int n, ...) { va_list ap; va_start(ap, n); double s = sumv(n, ap); va_end(ap); va_start(ap, n); s += getv()->g(n, ap); va_end(ap); return s; }
static const char *tx(char *b, const char *f, ...) { va_list ap; va_start(ap, f); text(b, f, ap); va_end(ap); return b; }
static long double st(long double a, ...) { va_list ap; va_start(ap, a); a += va_arg(ap, int); va_end(ap); return a; }
template <class T> T tm(T a, int n, ...) { va_list ap; va_start(ap, n); while (n--) a += va_arg(ap, T); va_end(ap); return a; }
int main() {
  { Self e = mk1(3.5L); std::printf("%ld %d\n", e.x, e.self == &e); }
  std::printf("%.30Lg\n", named(0.1L, 3, 1.5L, 1, 2.5L, 2, 0.3L, 3));
  std::printf("%.30Lg\n", named(0.1L, 9, 1.L, 1, 2.L, 2, 3.L, 3, 4.L, 4, 5.L, 5, 6.L, 6, 7.L, 7, 8.L, 8, 9.1L, 9));
  std::printf("%Lg %Lg\n", ret(2, 1.5, 2.5), ret(10, 1., 2., 3., 4., 5., 6., 7., 8., 9., 10.));
  many(1, 2.5, 3.5L, 4, 5, 6, 7, 8, 9, 1, 4.5, "%d %s %g %Lg %d", 7, "str", 1.25, 2.25L, 9);
  std::printf("%.30Lg\n", qstack(1, 2, 3, 4, 5, 6, 7, 8, 9.1L, 2, 1.5, 7L, 2.5L, 3.5, 8L, 4.5L));
  Self s = mk(1.5L, 2.5L, 7); std::printf("%ld %d\n", s.x, s.self == &s);
  std::printf("%g %g %zu %zu\n", fw(3, 1.5, 1, 2.5, 2, 3.5, 3), hold(3, 1.5, 1, 2.5, 2, 3.5, 3), sizeof(va_list), sizeof(Hold));
  char b[100]; std::printf("%s\n", tx(b, "%d-%s-%.3f-%Lg", 5, "x", 2.5, 3.5L));
  std::printf("%Lg %Lg %Lg\n", getv()->f(2, 1.5L, 2.5L), fp(2, 1.5, 2.5), fp == ret ? cfn(1, 3.0L) : 0);
  Self (*volatile mp)(long double) = mk1; Self (*volatile mv)(long double, ...) = mk; Self g = mp(4.5L), k = mv(1.5L, 2.5L, 7); std::printf("%ld %d %ld %d\n", g.x, g.self == &g, k.x, k.self == &k);
  long double (*volatile q)(long double, ...) = cfn; long double (*volatile w)(long double, ...) = st; std::printf("%Lg %Lg %g %Lg\n", q(1, 8.0L), w(2.5L, 4), tm(1.5, 2, 2.5, 3.5), tm(1.5L, 2, 2.5L, 3.5L));
}
EOC
  for f in vl1 vl2; do c++ -std=c++17 -O1 -c "$tmp/src/$f.cpp" -o "$tmp/$f.c.o"; done
  want=$(c++ "$tmp/vl1.c.o" "$tmp/vl2.c.o" -o "$tmp/vl" && "$tmp/vl")
  for o in -O0 -O2; do
    out=; for f in vl1 vl2; do rm -f "$tmp/$f.p.o"; out+=$("$nfcxx" -std=c++17 $o -c "$tmp/src/$f.cpp" -o "$tmp/$f.p.o" 2>&1); done
    for p in p.p p.c c.p; do
      rm -f "$tmp/vl"; got=$({ "$nfcxx" "$tmp/vl1.${p%.*}.o" "$tmp/vl2.${p#*.}.o" -o "$tmp/vl" && "$tmp/vl"; } 2>&1)
      if [ -n "$want" ] && [ "$got" = "$want" ]; then ok "pathb: va_list and variadic long double, $p $o"; else bad "pathb: va_list and variadic long double, $p $o" "$(diff <(echo "$want") <(echo "$got") | head -5) $out"; fi
    done
  done
fi

echo "pass $pass fail $fail"
[ $fail -eq 0 ]
