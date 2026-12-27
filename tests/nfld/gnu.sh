#!/usr/bin/env bash
# What GNU ld does by default or by option that needs more than taking the option (tests/nfld/run.sh runs this beside its own tests),
# and scripts/nfld-or-ld/ld, which runs the system's linker for what nfld does not do.
#   bash tests/nfld/gnu.sh
set -u
here=$(cd "$(dirname "$0")" && pwd -P); repo=$(cd "$here/../.." && pwd -P)
. "$here/lib.sh"

# functions found at their first call (-z lazy, the default): a library whose missing function is never called loads
cat > lazylib.c <<'END'
#include <stdio.h>
#include <string.h>
extern int absent(int); extern double mixed(int, double, long, double); __attribute__((weak)) extern int perhaps(void);
int never(int x) { return absent(x); }
double lib_calls(int n) { double s = 0; for (int i = 0; i < n; i++) s += mixed(i, i * 0.5, i * 3L, 0.25); return s; }
int lib_weak(void) { return perhaps ? perhaps() : -1; }
int (*lib_puts(void))(const char *) { return puts; }
END
cat > lazyuse.c <<'END'
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
double mixed(int a, double b, long c, double d) { return a + b + c + d; }
double lib_calls(int); int lib_weak(void); int (*lib_puts(void))(const char *);
int main(int argc, char **argv) {
  printf("%g %g %d %d\n", lib_calls(4), lib_calls(4), lib_weak(), lib_puts() == puts);
  void *h = dlopen(argv[1], RTLD_LAZY); printf("%d\n", h != NULL);
  return (int)strlen(argv[0]) * 0;
}
END
gcc -O1 -fPIC -c lazylib.c
for how in "-fPIE -pie" "-fno-pic -no-pie"; do
  gcc -O1 ${how% *} -c lazyuse.c
  for bind in lazy now; do
    gcc "${nfld[@]}" -shared -Wl,-z,$bind -o liblazy.so lazylib.o || bad "liblazy.so"
    sed 's/absent/puts2/' lazylib.c > plug.c; gcc "${nfld[@]}" -shared -fPIC -Wl,-z,$bind -o plug.so plug.c
    gcc "${nfld[@]}" ${how#* } -Wl,-z,$bind -Wl,--allow-shlib-undefined -o new lazyuse.o -L. -llazy -Wl,-rpath,'$ORIGIN'
    if [ $bind = lazy ]; then
      says "$how lazy" "$(printf '27.0 27 -1 1\n1' | sed 's/27.0/28/; s/27/28/')" ./new ./plug.so
      says "$how lazy, LD_BIND_NOW" "1" sh -c "LD_BIND_NOW=1 ./new ./plug.so 2>&1 | grep -c 'undefined symbol: absent'"
      says "$how lazy: the tables" "JMPREL PLTGOT PLTREL PLTRELSZ" sh -c "readelf -dW new | grep -oE '\((JMPREL|PLTGOT|PLTREL|PLTRELSZ)\)' | tr -d '()' | sort | tr '\n' ' ' | sed 's/ \$//'"
      says "$how lazy: no NOW" "0" sh -c "readelf -dW new liblazy.so | grep -c NOW"
    else
      says "$how now" "1" sh -c "./new ./plug.so 2>&1 | grep -c 'undefined symbol: absent'"
      says "$how now: said" "2" sh -c "readelf -dW new | grep -c NOW"
    fi
    says "$how $bind: readelf's warnings" "" sh -c 'readelf -aW new liblazy.so 2>&1 > /dev/null'
  done
done

# what a shared library needs and nothing has
gcc "${nfld[@]}" -shared -o liblazy.so lazylib.o
refuses "undefined symbol absent, used in ./liblazy.so" lazyuse.o -L. -llazy -lc -e main -L"$libs"
echo 'int absent(int x) { return x; }' > has.c; gcc -shared -fPIC -Wl,-soname,libhas.so -o libhas.so has.c
gcc "${nfld[@]}" -shared -o libneeds.so lazylib.o -L. -lhas
gcc "${nfld[@]}" -no-pie -o new lazyuse.o libneeds.so -Wl,-rpath-link,. && ok || bad "-rpath-link"
mkdir -p sub; mv libhas.so sub/ # (a library that is not found is nobody's error here)
gcc "${nfld[@]}" -no-pie -o new lazyuse.o libneeds.so && ok || bad "a library's library that is not there"

# equal constants and equal strings of wide characters are there once
for i in 1 2 3; do
  cat > merge$i.c <<END
#include <wchar.h>
double c$i(double x) { return x * 3.14159265358979 + $i.5; }
typedef float v4 __attribute__((vector_size(16))); v4 v$i(v4 x) { return x * (v4){1.5f, 2.5f, 3.5f, 4.5f}; }
const wchar_t *w$i(void) { return L"the same wide text"; } const wchar_t *u$i(void) { return L"text $i"; }
const __CHAR16_TYPE__ *s$i(void) { return u"sixteen bits"; }
END
  gcc -O2 -fPIC -c merge$i.c
done
cat > mergeuse.c <<'END'
#include <stdio.h>
#include <wchar.h>
typedef float v4 __attribute__((vector_size(16)));
#define D(i) double c##i(double); v4 v##i(v4); const wchar_t *w##i(void), *u##i(void); const __CHAR16_TYPE__ *s##i(void);
D(1) D(2) D(3)
#define P(i) { v4 r = v##i((v4){1, 2, 3, 4}); printf("%g %g %g %ls %ls %c\n", c##i(2), r[0], r[3], w##i(), u##i(), s##i()[3]); }
int main(void) { P(1) P(2) P(3) return 0; }
END
gcc -O1 -c mergeuse.c -fPIC
for mode in -pie -no-pie -static; do same "merged constants" gcc $mode mergeuse.o merge1.o merge2.o merge3.o; done
size_of() { readelf -SW "$1" | sed -n 's/^ *\[ *[0-9]*\] //p' | awk '$1 == ".rodata" { print $5 }'; }
gcc -shared -o ref.so merge1.o merge2.o merge3.o; gcc "${nfld[@]}" -shared -o new.so merge1.o merge2.o merge3.o; gcc "${nfld[@]}" -Wl,-O0 -shared -o big.so merge1.o merge2.o merge3.o
[ $((16#$(size_of new.so))) -le $((16#$(size_of ref.so) + 16)) ] && [ $((16#$(size_of new.so))) -lt $((16#$(size_of big.so))) ] && ok ||
  bad "merged constants: .rodata is 0x$(size_of new.so) bytes, 0x$(size_of ref.so) by the system's, 0x$(size_of big.so) with -O0"

# addresses that are given, and larger pages
cat > at.c <<'END'
#include <stdio.h>
#include <stdexcept>
int data = 5; int zero[100]; thread_local int tls = 7; const char *const table[] = {"a", "b"};
int main() { try { throw std::runtime_error("x"); } catch (std::exception &e) { printf("%s %d %d %d %s\n", e.what(), data, zero[7], tls, table[1]); } }
END
g++ -xc++ -O1 -c at.c -o at.o -fPIC
for o in -Ttext=0x600000 -Ttext=700000 --section-start=.text=0x600000 "-Tdata=0x800000" "-Tbss=0x900000" "-Ttext=0x600000 -Wl,-Tdata=0x800000 -Wl,-Tbss=0xa00000" \
    -Ttext-segment=0x1000000 --image-base=0x2000000 "-z -Wl,max-page-size=0x200000" "-z -Wl,max-page-size=65536" "-z -Wl,norelro -Wl,-Tdata=0x800000"; do
  for mode in -no-pie -static; do
    # shellcheck disable=SC2086
    g++ "${nfld[@]}" $mode -Wl,$o -o new at.o && says "$o $mode" "x 5 0 7 b" ./new || bad "$o $mode: the link"
    says "$o $mode: readelf's warnings" "" sh -c 'readelf -aW new 2>&1 > /dev/null'
  done
done
g++ "${nfld[@]}" -pie -Wl,-z,max-page-size=0x200000 -o new at.o && says "-z max-page-size -pie" "x 5 0 7 b" ./new || bad "-z max-page-size -pie: the link"
says "-z max-page-size: the segments" "0x200000" sh -c "readelf -lW new | awk '/LOAD/ { print \$NF }' | sort -u"
[ "$(stat -c %s new)" -lt 200000 ] && ok || bad "-z max-page-size: $(stat -c %s new) bytes"
g++ "${nfld[@]}" -no-pie -Wl,-Ttext=0x600000 -o new at.o; says "-Ttext: the address" "0000000000600000" sh -c "readelf -SW new | sed 's/^ *\[ *[0-9]*\] //' | awk '\$1 == \".text\" { print \$3 }'"
leaves "section .text at 0x1000" -Ttext=0x1000 at.o --unresolved-symbols=ignore-all -e main

# an address in a read-only section, which the dynamic linker has to write
cat > trel.s <<'END'
.text
.globl get
.type get, @function
get: GET
.section .note.GNU-stack,"",@progbits
END
echo 'int value = 42;' > tval.c; echo '#include <stdio.h>
int get(void); int main(void) { printf("%d\n", get()); }' > tuse.c
case $arch in aarch64) get='ldr x0, =value; ldr w0, [x0]; ret' ;; *) get='movabs $value, %rax; mov (%rax), %eax; ret' ;; esac
sed -i "s/GET/$get/; s/@function/%function/" trel.s
gcc -fPIC -c trel.s tval.c tuse.c
gcc "${nfld[@]}" -shared -o libt.so trel.o tval.o 2> err; says "DT_TEXTREL: a warning" "1" grep -c 'warning: trel.o(.text): .*DT_TEXTREL' err
gcc "${nfld[@]}" -shared -Wl,-z,notext -o libt.so trel.o tval.o 2> err; says "-z notext: none" "" cat err
gcc "${nfld[@]}" -o new tuse.o -L. -lt -Wl,-rpath,'$ORIGIN' && says "DT_TEXTREL in a library" "42" ./new || bad "DT_TEXTREL in a library: the link"
gcc "${nfld[@]}" -pie -Wl,-z,notext -o new tuse.o trel.o tval.o && says "DT_TEXTREL in a program" "42" ./new || bad "DT_TEXTREL in a program: the link"
refuses "needs an object compiled with -fPIC" -shared -z text trel.o tval.o

# --trace: the files, on the standard output
says "--trace" "tuse.o libt.so" sh -c "gcc -B '$repo/scripts/nfld-bin' -Wl,--trace -o new tuse.o -L. -lt 2> /dev/null | grep -oE '(tuse.o|libt.so)$' | tr '\n' ' ' | sed 's/ \$//'"

# options that change nothing
gcc "${nfld[@]}" -Wl,-z,cet-report=error -Wl,-z,x86-64-v2 -o new tuse.o trel.o tval.o -no-pie && says "-z cet-report" "42" ./new || bad "-z cet-report: the link"

# scripts/nfld-or-ld: nfld's links, its errors, and the system's linker for the rest
or=(-B "$repo/scripts/nfld-or-ld"); export NFLD_FALLBACK_LOG=$PWD/log; : > log
gcc "${or[@]}" -no-pie -o new tuse.o trel.o tval.o && says "nfld-or-ld: nfld's" "42" ./new; says "nfld-or-ld: no other linker" "" cat log
gcc "${or[@]}" -o new tuse.o 2> err; says "nfld-or-ld: an error is one" "1 nfld: undefined symbol get, used in tuse.o(.text)" sh -c 'echo "$(grep -c "undefined symbol get" err) $(grep nfld: err)"'
says "nfld-or-ld: an error has no other linker" "" cat log
gcc -O2 -flto -c tval.c tuse.c && gcc "${or[@]}" -flto -O2 -no-pie -o new tuse.o tval.o trel.o && says "nfld-or-ld -flto" "42" ./new || bad "nfld-or-ld -flto: the link"
says "nfld-or-ld -flto: no other linker" "" cat log

# link-time optimization: the program does what the one of GNU ld does, whatever is optimized and wherever it is
mkdir lto; cd lto || exit 1
cat > a.cpp <<'END'
#include <iostream>
#include <map>
#include <stdexcept>
#include <vector>
inline int counted(int x) { static int n = 0; return n += x; }
int f(int); int g(int); extern int table[4]; __attribute__((weak)) int maybe();
int w(int x) { return x + 1; }
int main() {
  std::map<int, std::vector<int>> m; m[f(2)].push_back(g(3));
  try { m.at(77); } catch (const std::out_of_range &) { std::cout << "caught "; }
  std::cout << m.begin()->first << " " << m.begin()->second[0] << " " << counted(1) << " " << table[2] << " " << (maybe ? 1 : 0) << "\n";
}
END
cat > b.cpp <<'END'
inline int counted(int x) { static int n = 0; return n += x; }
int plain(int); int table[4] = {1, 2, 3, 4}; __attribute__((weak)) int w(int x) { return x + 50; }
int f(int x) { return plain(x) + counted(1); } int g(int x) { return w(x) * 2; }
END
cat > c.cpp <<'END'
inline int counted(int x) { static int n = 0; return n += x; }
int used_by_plain(int); int plain(int x) { return used_by_plain(x) + counted(1); }
END
echo 'int used_by_plain(int x) { return x * 10; } int never(int x) { return x; }' > d.cpp
printf '#include <cstdio>\nstruct S { S() { puts("constructed"); } } s; int only_trees_ask() { return 3; }\n' > e.cpp
echo 'int only_trees_ask(); static int unused() { return only_trees_ask(); } int (*volatile fp)(); int other() { if (0) fp = unused; return 0; }' > g.cpp
g++ -flto -O2 -fPIC -c a.cpp b.cpp d.cpp g.cpp; g++ -O2 -fPIC -c c.cpp e.cpp; g++ -flto -ffat-lto-objects -O2 -fPIC -c -o fat.o b.cpp; gcc-ar rcs libx.a b.o c.o d.o e.o
for mode in "" "-no-pie" "-static" "-g -flto=2" "-Wl,--gc-sections"; do
  for how in "a.o b.o c.o d.o" "c.o a.o -L. -lx" "a.o -Wl,--whole-archive libx.a -Wl,--no-whole-archive g.o" "a.o g.o libx.a" "a.o fat.o c.o d.o"; do
    g++ -flto -O2 $mode -o ref $how && ./ref > ref.out; rm -f new
    g++ "${nfld[@]}" -flto -O2 $mode -o new $how && says "-flto $mode $how" "$(cat ref.out)" ./new || bad "-flto $mode $how: the link"
  done
done
says "-flto: what is not used is gone" "0" sh -c "nm new | grep -c never"
g++ "${nfld[@]}" -flto -O2 -shared -o libs.so b.o c.o d.o && g++ "${nfld[@]}" -flto -O2 -o new a.o -L. -ls -Wl,-rpath,. && says "-flto: a library" "caught 23 8 3 3 0" ./new
echo '{ global: _Z1fi; local: *; };' > v.map
g++ "${nfld[@]}" -flto -O2 -shared -Wl,--version-script=v.map -o libv.so b.o c.o d.o; says "-flto: a version script" "_Z1fi" sh -c "nm -D --defined-only libv.so | cut -d' ' -f3"
says "-flto: nothing is left over" "" sh -c 'ls | grep "ltrans\|\.res\|args\|objects"'
g++ "${nfld[@]}" -flto -O2 -o e a.o b.o d.o 2> err; says "-flto: an undefined name" "1" sh -c 'grep "undefined symbol _Z5plaini" err | wc -l | tr -d " "'
cd ..
if [ "$arch" = x86_64 ]; then # (a script is AArch64's other linker's anyway)
  echo 'SECTIONS { .mine : { *(.mine) } } INSERT AFTER .data;' > ins.ld; : > log
  gcc "${or[@]}" -flto -O2 -no-pie -Wl,-T,ins.ld -o new tuse.o tval.o trel.o && says "nfld-or-ld -flto -T" "42" ./new || bad "nfld-or-ld -flto -T: the link"
  says "nfld-or-ld -flto -T: the reason" "nfld: -T with link-time optimization" cat log
fi
gcc -c tval.c tuse.c; : > log
gcc "${or[@]}" -no-pie -Wl,--emit-relocs -o new tuse.o tval.o trel.o && says "nfld-or-ld --emit-relocs" "42" ./new || bad "nfld-or-ld --emit-relocs: the link"
says "nfld-or-ld --emit-relocs: the reason" "nfld: --emit-relocs: not supported yet" cat log
says "nfld-or-ld --version" "1" sh -c "'$repo/scripts/nfld-or-ld/ld' --version | grep -c '^GNU ld'"
PATH=$repo/scripts/nfld-or-ld:$PATH "$repo/scripts/nfld-or-ld/ld" --version > out 2>&1 && ok || bad "nfld-or-ld first in PATH: $(head -1 out)"
unset NFLD_FALLBACK_LOG
echo "nfld against GNU ld: $pass passed, $fail failed"
[ "$fail" = 0 ]
