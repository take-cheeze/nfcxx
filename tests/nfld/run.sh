#!/usr/bin/env bash
# nfld (scripts/nfld.rb, docs/notes/nfld.md): programs and shared libraries linked by it and by the system's ld
# do the same; what it does not take
# is an error; the native build, when it is fresh, writes the same bytes as Ruby.   bash tests/nfld/run.sh
# NFLD_REQUIRE_NATIVE=1: a missing native build is a failure.
set -u
here=$(cd "$(dirname "$0")" && pwd -P); repo=$(cd "$here/../.." && pwd -P)
case "$(uname -sm)" in "Linux x86_64" | "Linux aarch64") ;; *) echo "nfld: skipped (Linux x86-64 and arm64 only)"; exit 0 ;; esac
. "$here/lib.sh"
# the options' tests, those of what GNU ld does and the linker scripts' at the same time (options.sh, gnu.sh, script.sh, riscv.sh, compress.sh, emit.sh, mold-options.sh)
bash "$here/options.sh" > options.log 2>&1 & options=$!
bash "$here/gnu.sh" > gnu.log 2>&1 & gnu=$!
own=""; if [ "$arch" = aarch64 ]; then bash "$here/aarch64.sh" > own.log 2>&1 & own=$!; fi # (what is AArch64's only)
bash "$here/script.sh" > script.log 2>&1 & script=$!
bash "$here/riscv.sh" > riscv.log 2>&1 & riscv=$!
bash "$here/compress.sh" > compress.log 2>&1 & compress=$!
bash "$here/emit.sh" > emit.log 2>&1 & emit=$!
bash "$here/mold-options.sh" > mold.log 2>&1 & mold=$!

compilers=(g++); command -v clang++ > /dev/null && compilers+=(clang++)
for cxx in "${compilers[@]}"; do
  for flags in "-O0" "-O2 -g" "-O2 -fPIC -ffunction-sections -fdata-sections" "-O1 -fno-pic -mcmodel=$model"; do
    [ "$cxx $arch ${flags##*=}" != "clang++ aarch64 large" ] || continue # (clang 18 crashes on exceptions there)
    # shellcheck disable=SC2086
    "$cxx" $flags -c -o main.o "$here/main.cpp" && "$cxx" $flags -c -o other.o "$here/other.cpp" || { bad "$cxx $flags: compile"; continue; }
    same "$cxx $flags" "$cxx" -static main.o other.o
    case $flags in *no-pic*) same "$cxx $flags" "$cxx" -no-pie main.o other.o; continue ;; esac
    [ "$cxx" = g++ ] || [ "$flags" != -O0 ] || continue # (clang's default need not be position-independent)
    case $flags in *fPIC*)
      for mode in -pie -no-pie -static-pie -rdynamic "-static-libstdc++ -static-libgcc" "-s"; do
        # shellcheck disable=SC2086
        same "$cxx $flags" "$cxx" $mode main.o other.o
      done ;;
    esac
  done
done
for flags in "" "-fcommon -O2 -fPIC"; do
  for i in 1 2 3; do gcc -w -std=gnu89 -DPART=$i -c -o "part$i.o" "$here/lib.c" || bad "compile part $i"; done
  rm -f libparts.a; ar rcs libparts.a part1.o part2.o part3.o
  # shellcheck disable=SC2086
  gcc $flags -c -o archive.o "$here/archive.c" || bad "compile archive.c"
  same "archive $flags" gcc -static archive.o -L. -lparts
  same "archive $flags" gcc -no-pie archive.o -L. -lparts
  same "archive $flags" gcc -pie archive.o -L. -lparts
done
grep -q '^1 99 -1 0$' new.out || bad "archive: a weak reference read a member"
# a member that defines two of the wanted names is read once: another that has only the second stays out
echo 'int first(void) { return 1; } __attribute__((weak)) int second(void) { return 2; }' > both.c
echo '__attribute__((weak)) int second(void) { return 3; } int only_here = 4;' > again.c
echo 'int first(void), second(void); int main(void) { return first() + second() - 3; }' > two.c
gcc -c both.c again.c two.c && rm -f libtwice.a && ar rcs libtwice.a both.o again.o
same "a member for two names" gcc -static two.o -L. -ltwice
says "no second member for a name that is defined" "0" sh -c "nm new | grep -c only_here"
# -static: -lNAME in AS_NEEDED of a script is the archive, in its place (the archive before it in the order defines the
# name first: what the driver's own script of libraries relies on, scripts/pathb-ldrt.rb)
echo 'int which(void) { return 1; }' > w1.c; echo 'int which(void) { return 2; }' > w2.c
echo 'int which(void); int main(void) { return which(); }' > wm.c
gcc -c w1.c w2.c wm.c && rm -f libw1.a libw2.a && ar rcs libw1.a w1.o && ar rcs libw2.a w2.o
echo "INPUT ( AS_NEEDED ( -lw1 ) $PWD/libw2.a )" > order.a
same "an archive in AS_NEEDED of a script" gcc -static wm.o -L. order.a
./new; says "... is read in its place" "1" echo $?
# an object aligned to more than a page: its PT_LOAD says so, which is what places a position-independent image there
echo 'struct big { char b[64]; } __attribute__((aligned(16384))); struct big one; struct big two = { { 1 } };
int main(void) { return ((unsigned long)&one % 16384 != 0) + 2 * ((unsigned long)&two % 16384 != 0); }' > wide.c
gcc -c -fPIE wide.c
for mode in -pie -no-pie -static-pie; do
  same "an object aligned to more than a page" gcc $mode wide.o
  for n in 1 2 3 4 5 6 7 8; do ./new || { bad "an object aligned to more than a page, $mode: run $n says $?"; break; }; done
done

# A shared library and its program, each linked by the system's linker and by nfld, in every combination
mkdir -p by-sys by-new
for cxx in "${compilers[@]}"; do
  for opt in -O0 -O2; do
    "$cxx" $opt -fPIC -c -o shlib.o "$here/shlib.cpp" || { bad "$cxx $opt: compile shlib.cpp"; continue; }
    "$cxx" -shared -Wl,-soname,libsh.so -o by-sys/libsh.so shlib.o || bad "the system's linker: libsh.so"
    "$cxx" "${nfld[@]}" -shared -Wl,-soname,libsh.so -o by-new/libsh.so shlib.o || bad "$cxx $opt: nfld: libsh.so"
    for how in "-fPIE -pie" "-fno-pie -no-pie" "-fPIC -pie"; do
      "$cxx" $opt ${how% *} -c -o shmain.o "$here/shmain.cpp" || bad "compile shmain.cpp"
      "$cxx" ${how#* } -o ref shmain.o -Lby-sys -lsh -Wl,-rpath,'$ORIGIN/by-sys' && timeout 60 ./ref > ref.out 2>&1 || bad "$cxx $opt $how: the reference"
      for lib in sys new; do
        for linker in sys new; do
          [ $lib$linker = syssys ] && continue
          with=(); [ $linker = new ] && with=("${nfld[@]}")
          rm -f prog
          "$cxx" ${with[@]+"${with[@]}"} ${how#* } -o prog shmain.o -Lby-$lib -lsh -Wl,-rpath,'$ORIGIN/by-'$lib && timeout 60 ./prog > new.out 2>&1
          rc=$?
          if [ $rc = 0 ] && cmp -s ref.out new.out; then ok; else bad "$cxx $opt $how: library by $lib, program by $linker: exit $rc"; diff ref.out new.out | head -5; fi
        done
      done
    done
  done
done

# (clang binds a file's calls of its own functions when it compiles: g++'s)
g++ -O2 -fPIC -c -o shlib.o "$here/shlib.cpp"; g++ "${nfld[@]}" -shared -o by-new/libsh.so shlib.o && ./prog > new.out 2>&1
says "the program's definition replaces the library's" "21 3022 1007" sed -n 2p new.out
g++ "${nfld[@]}" -shared -Wl,-Bsymbolic -o by-new/libsh.so shlib.o && ./prog > new.out 2>&1
says "-Bsymbolic" "11 3022 1007" sed -n 2p new.out
# a plugin: found by dlopen, it uses the program's names (-rdynamic) and leaves a name undefined that the program has
cat > plug.c <<'END'
extern int host(int); extern __thread int host_tls; static __thread int mine = 5; __thread int seen = 6;
int plug(int x) { mine += x; seen += x; host_tls++; return host(x) + mine + seen; }
END
cat > host.c <<'END'
#include <dlfcn.h>
#include <stdio.h>
__thread int host_tls = 1;
int host(int x) { return x * 100; }
int main(void) {
  void *h = dlopen("./plug.so", RTLD_NOW | RTLD_LOCAL);
  if (!h) { puts(dlerror()); return 1; }
  int (*plug)(int) = (int (*)(int))dlsym(h, "plug");
  int a = plug(2), b = plug(3);
  printf("%d %d %d %d\n", a, b, host_tls, *(int *)dlsym(h, "seen"));
  return 0;
}
END
gcc -O2 -fPIC -c plug.c && gcc -O2 -c host.c && gcc "${nfld[@]}" -shared -o plug.so plug.o && gcc "${nfld[@]}" -rdynamic -o host host.o || bad "plugin: link"
says "plugin" "215 321 3 11" ./host
# only the libraries that are used, by the names they give themselves; the tables hold together
says "as-needed" "libc.so.6" sh -c "readelf -dW host | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'"
gcc "${nfld[@]}" -Wl,--no-as-needed -o host2 host.o -lm -Wl,-rpath,/a:/b -Wl,-rpath,/c -Wl,--disable-new-dtags
says "no-as-needed, rpath" "libm.so.6 libc.so.6 /a:/b:/c" sh -c "readelf -dW host2 | sed -n -e 's/.*(NEEDED).*\[\(.*\)\]/\1/p' -e 's/.*(RPATH).*\[\(.*\)\]/\1/p' | tr '\n' ' ' | sed 's/ \$//'"
says "readelf's warnings" "" sh -c 'readelf -aW prog 2>&1 > /dev/null; readelf -aW by-new/libsh.so 2>&1 > /dev/null; readelf -aW plug.so 2>&1 > /dev/null'
says "the parts read-only after the start" "0" sh -c "readelf -lW prog | grep -c 'LOAD.*RWE'"

# the native build: the same bytes
"$cxx" -fPIC -O2 -c -o main.o "$here/main.cpp"; "$cxx" -fPIC -O2 -c -o other.o "$here/other.cpp"
for args in "-static main.o other.o" "-pie main.o other.o" "-no-pie shmain.o -Lby-sys -lsh" "-static-pie main.o other.o" "-shared shlib.o"; do
  # shellcheck disable=SC2086
  same_bytes $args
done

# the native build has mrbbc's type flow (tests/nfld/typeflow.rb; the lowering needs the gems of the Gemfile)
if [ -n "$native" ] && (cd "$repo" && ruby -e 'require "bundler/setup"' > /dev/null 2>&1); then
  if (cd "$repo" && bundle exec ruby tests/nfld/typeflow.rb); then ok; else bad "type flow of the native build"; fi
fi

if [ -n "$native" ]; then # (what depends on the backend, but is in no comparison: the machine without -m, and a random build ID)
  echo 'void _start(void) { for (;;) {} }' > alone.c; gcc -c alone.c
  ruby "$repo/scripts/nfld.rb" -o ruby.out alone.o; "$repo/build/mrbbc-scripts/nfld" -o out alone.o
  if cmp ruby.out out; then ok; else bad "the native build without -m"; fi
  "$repo/build/mrbbc-scripts/nfld" --build-id=uuid -o out alone.o; "$repo/build/mrbbc-scripts/nfld" --build-id=uuid -o out2 alone.o
  if cmp -s out out2; then bad "a random build ID: the same twice"; else ok; fi
  says "a random build ID by the native build" "32" sh -c "readelf -nW out | awk '/Build ID/ { print length(\$NF) }'"
fi

echo 'extern int missing(void); void _start(void) { missing(); }' > u.c; gcc -c u.c
echo 'int twice = 1; void _start(void) {}' > t1.c; echo 'int twice = 2;' > t2.c; gcc -c t1.c t2.c
gcc -shared -fPIC -o s.so t2.c; echo 'VERSION { x; }' > script; ar rcS noindex.a t2.o; head -c 200 t1.o > cut.o
gcc -m32 -c -o m32.o t2.c 2> /dev/null && leaves "not a file for little-endian $machine" t1.o m32.o
cp t2.o alien.o; printf '\025' | dd of=alien.o bs=1 seek=18 conv=notrunc 2> /dev/null # (64-bit PowerPC, 21)
leaves "alien.o: not a file for little-endian $machine" t1.o alien.o
refuses "undefined symbol missing, used in u.o(.text)" u.o
refuses "duplicate symbol twice: t1.o and t2.o" t1.o t2.o
refuses "a shared library in a -static link" -static t1.o s.so
refuses "VERSION: a { is missing before" -T script t1.o
refuses "cannot open x" -shared --version-script=x t1.o
echo 'V1 { a; ' > open.map; refuses "open.map: a } is missing" -shared --version-script=open.map t1.o
echo '__asm__(".symver f, g@@NONE"); void f(void) {}' > symver.c; gcc -fPIC -c symver.c
refuses "no version NONE in a --version-script" -shared symver.o
refuses "missing is not defined in an object" -shared --defsym=a=missing t1.o
gcc -flto -c -o lto.o t2.c && leaves "lto.o: an object of link-time optimization" lto.o
refuses "undefined symbol missing" -pie u.o s.so
# a name that many places use is one line, so that the others are named too
{ echo 'extern int often(int), seldom(int);'; for n in $(seq 30); do echo "int f$n(int x) { return often(x + $n); }"; done; echo 'int _start(void) { return seldom(1); }'; } > many.c
gcc -c -ffunction-sections many.c
refuses "undefined symbol seldom, used in many.o" many.o
says "a missing name is said once" "1" sh -c 'grep -c "undefined symbol often" err'
refuses "undefined symbol missing" -shared -z defs u.o
echo 'int near = 1; int get(void) { return near; }' > np2.c; gcc -O2 -fno-pic -fno-section-anchors -c np2.c
refuses "needs an object compiled with -fPIC" -shared np2.o
ruby "$repo/scripts/nfld.rb" -shared -o undef.so u.o && ok || bad "an undefined name in a shared library"
leaves "unknown option --frobnicate" --frobnicate t1.o
refuses "cannot find -lnosuch" t1.o -lnosuch
refuses "cannot open none.o" none.o
leaves "neither an object" script
refuses "the archive has no index" t1.o noindex.a
refuses "cut.o:" cut.o
refuses "undefined symbol start_here: the program has no entry" -e start_here t2.o

# a response file with quotes, --whole-archive, -s
mkdir "a dir"; cp t1.o "a dir/t1.o"; printf -- '-s "a dir/t1.o" --whole-archive\nlibw.a --no-whole-archive -o rsp' > args
echo 'int whole_marker = 3;' > w.c; gcc -c w.c; ar rcs libw.a w.o
ruby "$repo/scripts/nfld.rb" @args && [ -x rsp ] && ! readelf -SW rsp | grep -q symtab && ok || bad "response file"
ruby "$repo/scripts/nfld.rb" -o whole t1.o --whole-archive libw.a && nm whole | grep -q ' D whole_marker' && ok || bad "--whole-archive"

wait $options; rc=$?; cat options.log
[ $rc = 0 ] || bad "options.sh"
wait $gnu; rc=$?; cat gnu.log
[ $rc = 0 ] || bad "gnu.sh"
if [ -n "$own" ]; then wait "$own"; rc=$?; cat own.log; [ $rc = 0 ] || bad "aarch64.sh"; fi
wait $script; rc=$?; cat script.log
[ $rc = 0 ] || bad "script.sh"
wait $riscv; rc=$?; cat riscv.log
[ $rc = 0 ] || bad "riscv.sh"
wait $compress; rc=$?; cat compress.log
[ $rc = 0 ] || bad "compress.sh"
wait $emit; rc=$?; cat emit.log
[ $rc = 0 ] || bad "emit.sh"
wait $mold; rc=$?; cat mold.log
[ $rc = 0 ] || bad "mold-options.sh"
echo "nfld: $pass passed, $fail failed"
[ "$fail" = 0 ]
