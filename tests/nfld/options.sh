#!/usr/bin/env bash
# The options that programs' builds give their linker (tests/nfld/run.sh runs this beside its own tests), against the system's ld.
#   bash tests/nfld/options.sh
set -u
here=$(cd "$(dirname "$0")" && pwd -P); repo=$(cd "$here/../.." && pwd -P)
. "$here/lib.sh"

# --gc-sections: the same behaviour with less in it; what a kept function refers to stays, and what only a dropped one does goes
cat > gc.cpp <<'END'
#include <cstdio>
#include <stdexcept>
struct Item { const char *name; };
#define ITEM(n) __attribute__((used, section("items"))) static const Item item_##n = {#n}
ITEM(one); ITEM(two);
__attribute__((used, section("others"))) static const Item other_item = {"other"};
__attribute__((used, retain, section(".rodata.kept"))) static const char kept_text[] = "retained";
extern "C" const Item __start_items[], __stop_items[];
const char used_text[] = "used", dropped_text[] = "dropped text";
const char *dropped_user() { return dropped_text; }
int dropped_thrower(int x) { try { if (x) throw std::runtime_error("dropped"); } catch (std::exception &e) { return e.what()[0]; } return 0; }
int thrower(int x) { if (x) throw std::runtime_error("thrown"); return x; }
struct Early { Early() { puts("early"); } ~Early() { puts("late"); } } early;
thread_local int counted = 4; thread_local int dropped_tls = 5;
template <class T> T inlined(T x) { static T total; return total += x; }
int dropped_inline() { return inlined(2L); }
int main() {
  for (const Item *i = __start_items; i != __stop_items; i++) puts(i->name);
  try { thrower(1); } catch (std::runtime_error &e) { puts(e.what()); }
  printf("%s %d %d\n", used_text, counted, inlined(3));
}
END
gcc -shared -fPIC -o none.so -xc /dev/null
for flags in "-O2 -g" "-O1 -fPIC"; do
  # shellcheck disable=SC2086
  g++ $flags -ffunction-sections -fdata-sections -c gc.cpp || bad "compile gc.cpp"
  for mode in -static -pie -no-pie -static-pie; do
    same "gc-sections $flags" g++ $mode -Wl,--gc-sections gc.o
    says "gc-sections $flags $mode: dropped" "" sh -c "nm -C new | grep -v GLOBAL__ | grep -E 'dropped|inlined<long>'"
    says "gc-sections $flags $mode: kept" "2" sh -c "nm -C new | grep -cE 'kept_text|item_one'"
  done
done
g++ "${nfld[@]}" -o big gc.o && says "without --gc-sections" "1" sh -c "nm -C big | grep -c 'dropped_thrower(int)$'"
g++ "${nfld[@]}" -Wl,--gc-sections -Wl,--print-gc-sections -Wl,-u,_Z12dropped_userv -o new gc.o 2> err
says "--print-gc-sections" "1" grep -c 'removing unused section .text._Z15dropped_throweri in gc.o' err
says "-u keeps" "2" sh -c "nm -C new | grep -cE 'dropped_(user|text)'"
says "nothing dangles" "" sh -c 'readelf -aW new 2>&1 > /dev/null; readelf --debug-dump=info,line,frames-interp new 2>&1 > /dev/null'
g++ "${nfld[@]}" -shared -Wl,--gc-sections -o gc.so gc.o && says "gc-sections -shared keeps what others see" "1" sh -c "nm -DC gc.so | grep -c 'dropped_thrower(int)$'"

# a version script: names hidden, two versions of one, and a program that was linked with the first library
cat > ver1.c <<'END'
int calc(int x) { return x + 1; } int helper_a(int x) { return calc(x); } int not_listed(void) { return 7; }
END
cat > ver2.c <<'END'
__asm__(".symver calc_old, calc@LIB_1"); __asm__(".symver calc_new, calc@@LIB_2");
int calc_old(int x) { return x + 1; } int calc_new(int x) { return x + 1000; } int helper_a(int x) { return calc_new(x); }
int not_listed(void) { return 7; }
END
echo 'LIB_1 { global: calc; helper_[a-c]; local: *; };' > ver1.map
printf '/* two */ LIB_1 { global: calc; "helper_a"; local: *; };\nLIB_2 { # more\n calc; extern "C" { added; }; } LIB_1;\n' > ver2.map
cat > veruse.c <<'END'
#include <stdio.h>
int calc(int), helper_a(int); int main(void) { printf("%d %d\n", calc(1), helper_a(1)); return 0; }
END
gcc -O2 -fPIC -c ver1.c ver2.c && gcc -c veruse.c; mkdir -p v
for first in sys new; do
  with=(); [ $first = new ] && with=("${nfld[@]}")
  gcc ${with[@]+"${with[@]}"} -shared -Wl,-soname,libv.so -Wl,--version-script=ver1.map -o v/libv.so ver1.o || bad "libv.so version 1 by $first"
  says "version script by $first: what others see" "calc@@LIB_1 helper_a@@LIB_1" sh -c "nm -D --defined-only --with-symbol-versions v/libv.so | grep -v ' A ' | sed 's/.* //' | sort | tr '\n' ' ' | sed 's/ \$//'"
  gcc "${nfld[@]}" -o veruse veruse.o -Lv -lv -Wl,-rpath,'$ORIGIN/v'
  says "version script by $first: run" "2 2" ./veruse
  gcc "${nfld[@]}" -shared -Wl,-soname,libv.so -Wl,--version-script,ver2.map -o v/libv.so ver2.o || bad "libv.so version 2"
  says "an old program and a new library" "2 1001" ./veruse
  gcc -o veruse2 veruse.o -Lv -lv -Wl,-rpath,'$ORIGIN/v' && says "a new program" "1001 1001" ./veruse2
done
says "the versions' names" "calc@@LIB_2 calc@LIB_1 helper_a@@LIB_1" sh -c "nm -D --defined-only --with-symbol-versions v/libv.so | grep -v ' A ' | sed 's/.* //' | sort | tr '\n' ' ' | sed 's/ \$//'"
# A library's names are looked up in its own table by the native build and listed by Ruby (SharedFile#find): the same
# bytes for a name with its version, which is not the default one, and with a library that has no such table (--hash-style=sysv)
cat > verold.c <<'END'
#include <stdio.h>
__asm__(".symver calc_first, calc@LIB_1");
int calc_first(int), calc(int), helper_a(int); int main(void) { printf("%d %d %d\n", calc_first(1), calc(1), helper_a(1)); return 0; }
END
gcc -c verold.c || bad "compile verold.c"
gcc "${nfld[@]}" -o verold verold.o -Lv -lv -Wl,-rpath,'$ORIGIN/v' && says "a name with a version that is not the default" "2 1001 1001" ./verold
same_bytes verold.o -Lv -lv
says "--trace-symbol, a library's" "1" sh -c "gcc ${nfld[*]} -o verold verold.o -Lv -lv -Wl,-y,calc | grep -c 'libv.so: symbol calc'"
[ -z "$native" ] || says "--trace-symbol, a library's, by the native build" "1" sh -c "NFCXX_NFLD_BACKEND=mrbbc gcc ${nfld[*]} -o verold verold.o -Lv -lv -Wl,-y,calc | grep -c 'libv.so: symbol calc'"
gcc -shared -Wl,--hash-style=sysv -Wl,-soname,libsysv.so -Wl,--version-script=ver2.map -o v/libsysv.so ver2.o || bad "libsysv.so"
says "a library without .gnu.hash" "" sh -c "readelf -SW v/libsysv.so | grep -o '\.gnu\.hash'"
gcc "${nfld[@]}" -o versysv verold.o v/libsysv.so -Wl,-rpath,'$ORIGIN/v' && says "a library without .gnu.hash: run" "2 1001 1001" ./versysv
same_bytes verold.o v/libsysv.so
says "readelf's warnings about versions" "" sh -c 'readelf -aW v/libv.so 2>&1 > /dev/null'
echo '{ calc; local: *; };' > anon.map
gcc "${nfld[@]}" -shared -Wl,--version-script=anon.map -o anon.so ver1.o && says "a version script with no version" "calc" sh -c "nm -D --defined-only anon.so | sed 's/.* //'"

# --dynamic-list: a program's names that others see; in a library the names that others may replace
cat > dyn.c <<'END'
int one(void) { return 1; } int two(void) { return 2; } int sum(void) { return one() + two(); }
END
printf '#include <stdio.h>\nint one(void) { return 10; } int two(void) { return 20; } int sum(void); int main(void) { printf("%%d\\n", sum()); }\n' > dynuse.c
echo '{ one; };' > dyn.list; gcc -O1 -fno-inline -fPIC -c dyn.c
gcc "${nfld[@]}" -shared -Wl,--dynamic-list=dyn.list -o v/libdyn.so dyn.o && gcc "${nfld[@]}" -o dynuse dynuse.c -Lv -ldyn -Wl,-rpath,'$ORIGIN/v'
says "--dynamic-list -shared" "12" ./dynuse
gcc "${nfld[@]}" -Wl,--dynamic-list=dyn.list -o dynprog dynuse.c dyn.c -Wl,-z,muldefs && says "--dynamic-list" "one" sh -c "nm -D --defined-only dynprog | grep -E ' (one|two|sum)$' | sed 's/.* //'"
says "-z muldefs: the first one" "30" ./dynprog
gcc "${nfld[@]}" -Wl,--export-dynamic-symbol=t* -o dynprog dynuse.c dyn.c -Wl,--allow-multiple-definition && says "--export-dynamic-symbol" "two" sh -c "nm -D --defined-only dynprog | grep -E ' (one|two|sum)$' | sed 's/.* //'"
# --exclude-libs: an archive's names stay in
ar rcs libdyn.a dyn.o; echo 'int sum(void); int outer(void) { return sum(); }' > outer.c; gcc -fPIC -c outer.c
for libs in ALL libdyn.a libother.a; do
  want=outer; [ $libs = libother.a ] && want="one outer sum two"
  gcc "${nfld[@]}" -shared -Wl,--exclude-libs,$libs -o ex.so outer.o -L. -l:libdyn.a && says "--exclude-libs $libs" "$want" sh -c "nm -D --defined-only ex.so | sed 's/.* //' | sort | tr '\n' ' ' | sed 's/ \$//'"
done
# --wrap and --defsym
cat > wrap.c <<'END'
#include <stdio.h>
#include <stdlib.h>
void *__real_malloc(size_t); static int calls; void *__wrap_malloc(size_t n) { calls++; return __real_malloc(n); }
extern int aliased(int); extern char number[]; extern char data_at_4[]; char data[8] = "abcdefg"; int origin(int x) { return x * 3; }
int main(void) { char *volatile p = malloc(3); p[0] = 1; printf("%d %d %lx %c\n", calls, aliased(5), (long)number, data_at_4[0]); return 0; }
END
gcc -O1 -fPIC -c wrap.c && same "--wrap, --defsym" gcc -no-pie wrap.o -Wl,--wrap=malloc -Wl,--defsym=aliased=origin -Wl,--defsym,number=0x1234 -Wl,--defsym=data_at_4=data+4
says "--wrap, --defsym: the values" "1 15 1234 e" cat new.out
# compressed debug sections, also damaged
gcc -g3 -O1 -gz=none -c wrap.c -o plain.o; objcopy --compress-debug-sections=zlib plain.o gz.o
W="-Wl,--wrap=malloc -Wl,--defsym=aliased=origin -Wl,--defsym=number=1 -Wl,--defsym=data_at_4=data"
# shellcheck disable=SC2086
gcc "${nfld[@]}" $W -o from-gz gz.o && gcc "${nfld[@]}" $W -o from-plain plain.o
says "compressed debug sections" "" sh -c 'for s in info line str macro abbrev; do for f in gz plain; do objcopy -O binary --only-section=.debug_$s --set-section-flags .debug_$s=alloc from-$f $f.$s 2> /dev/null; done; [ -s gz.$s ] && cmp gz.$s plain.$s; done'
# TLS descriptors: in a library, and gone from a program
for std in $dialects; do
  g++ -O2 -fPIC -mtls-dialect=$std -c -o tls-lib.o "$here/shlib.cpp"; g++ -O2 -fPIC -mtls-dialect=$std -c -o tls-main.o "$here/main.cpp"; g++ -O2 -fPIC -mtls-dialect=$std -c -o tls-other.o "$here/other.cpp"
  mkdir -p tls-sys by-new; g++ -shared -Wl,-soname,libsh.so -o tls-sys/libsh.so tls-lib.o; g++ "${nfld[@]}" -shared -Wl,-soname,libsh.so -o by-new/libsh.so tls-lib.o
  for how in "-fPIC -pie" "-fPIC -no-pie"; do
    g++ -O2 ${how% *} -mtls-dialect=$std -c "$here/shmain.cpp" -o tls-use.o
    g++ ${how#* } -o ref tls-use.o -Ltls-sys -lsh -Wl,-rpath,'$ORIGIN/tls-sys'; g++ "${nfld[@]}" ${how#* } -o new tls-use.o -Lby-new -lsh -Wl,-rpath,'$ORIGIN/by-new'
    ./ref > ref.out; ./new > new.out; if cmp ref.out new.out; then ok; else bad "TLS $std $how"; fi
  done
  same "TLS $std" g++ -static tls-main.o tls-other.o; same "TLS $std" g++ -pie tls-main.o tls-other.o
done
g++ "${nfld[@]}" -shared -o by-new/libsh.so tls-lib.o # (the last: not descriptors)
# the build's hash, both hash tables, a map, the stack's size
echo 'int main(void) { return 0; }' > t-id.c
gcc "${nfld[@]}" -o id1 t-id.c -Wl,--build-id=sha1; gcc "${nfld[@]}" -o id2 t-id.c -Wl,--build-id=sha1; gcc "${nfld[@]}" -DX -g -o id3 t-id.c -Wl,--build-id=sha1
# (an old readelf warns of a build ID as short as the 4 bytes below)
id() { readelf -nW "$1" 2> /dev/null | sed -n 's/.*Build ID: //p'; }
if [ "$(id id1 | wc -c)" = 41 ] && [ "$(id id1)" = "$(id id2)" ] && [ "$(id id1)" != "$(id id3)" ]; then ok; else bad "--build-id: $(id id1) $(id id2) $(id id3)"; fi
# no hash named: checksums of the slices, as many bytes, another ID than the named hash's; one byte of the output changes it
gcc "${nfld[@]}" -o id6 t-id.c -Wl,--build-id; gcc "${nfld[@]}" -o id7 t-id.c -Wl,--build-id; gcc "${nfld[@]}" -DX -g -o id8 t-id.c -Wl,--build-id
gcc "${nfld[@]}" -o id9 t-id.c -Wl,--build-id=fast
if [ "$(id id6 | wc -c)" = 41 ] && [ "$(id id6)" = "$(id id7)" ] && [ "$(id id6)" != "$(id id8)" ] && [ "$(id id6)" != "$(id id1)" ] &&
   [ "$(id id9 | wc -c)" = 17 ]; then ok
else bad "--build-id with no hash named: $(id id6) $(id id7) $(id id8) $(id id1) $(id id9)"; fi
gcc "${nfld[@]}" -o id4 t-id.c -Wl,--build-id=0xdeadbeef && says "--build-id=0x" "deadbeef" id id4
gcc "${nfld[@]}" -o id5 t-id.c -Wl,--build-id=none && says "--build-id=none" "" id id5
for style in sysv gnu both; do
  gcc "${nfld[@]}" -shared -Wl,--hash-style=$style -Wl,-soname,libv.so -Wl,--version-script=ver1.map -o v/libv.so ver1.o && says "--hash-style=$style" "2 2" ./veruse
done
says "both hash tables" "GNU_HASH HASH" sh -c "readelf -dW v/libv.so | grep -oE '(GNU_)?HASH' | sort | tr '\n' ' ' | sed 's/ \$//'"
gcc "${nfld[@]}" -o mapped t-id.c -Wl,-Map=out.map -Wl,-z,stack-size=0x200000 && says "-Map" "$(nm mapped | sed -n 's/ T main//p')" sh -c "sed -n 's/ .* main\$//p' out.map"
says "-z stack-size" "0x200000" sh -c "readelf -lW mapped | awk '/GNU_STACK/ { print \$6 }'"
# an undefined name that is let through
echo '#include <stdio.h>
extern int nowhere(void); int main(int c, char **v) { (void)v; puts("runs"); return c > 5 ? nowhere() : 0; }' > hole.c; gcc -fPIC -c hole.c
for mode in -pie -static -no-pie; do
  gcc "${nfld[@]}" $mode -Wl,--unresolved-symbols=ignore-all -o hole hole.o && says "--unresolved-symbols=ignore-all $mode" "runs" ./hole
done
gcc "${nfld[@]}" -Wl,--warn-unresolved-symbols -o hole hole.o 2> err && says "--warn-unresolved-symbols" "nfld: warning: undefined symbol nowhere, used in hole.o(.text)" cat err
# a thin archive
rm -f thin.a; mkdir -p deep; cp dyn.o deep/a-member-with-a-long-name.o; ar rcsT thin.a deep/a-member-with-a-long-name.o outer.o
gcc "${nfld[@]}" -o thin dynuse.c thin.a -Wl,-z,muldefs && says "a thin archive" "30" ./thin
ruby -e 'd = File.binread("gz.o"); at = d.index("\x78\x9c".b) || d.index("\x78".b, 64); 40.times { |i| d.setbyte(at + 9 + i, d.getbyte(at + 9 + i) ^ 255) }; File.binwrite("damaged.o", d)'
refuses "its zlib data is damaged" -e origin --defsym=__wrap_malloc=origin --unresolved-symbols=ignore-all damaged.o

for args in "-Wl,--gc-sections,--build-id,-Map=out.map,--hash-style=both gc.o" "-shared -Wl,--version-script=ver2.map ver2.o" "$W gz.o"; do
  # shellcheck disable=SC2086
  same_bytes $args
done

# Several processes write a large output: the same bytes as one does, whatever the order of the relocations
cat > many.s <<'END'
.globl _start
.text
_start: ret
.section .debug_many,"",@progbits
.rept 200000
.quad _start+1
.long _start+2
.endr
.section .debug_plain,"",@progbits
.fill 3000000, 8, 0x1122334455667788
END
as -o many.o many.s
ruby -e 's = File.binread("many.o")
at = nil
shoff = s.unpack1("Q<", offset: 40)
s.unpack1("v", offset: 60).times { |i| h = s.byteslice(shoff + 64 * i, 64).unpack("VVQ<Q<Q<Q<"); at = h[4, 2] if h[1] == 4 && h[5] > 4000000 }
rows = s.byteslice(*at)
s[at[0], at[1]] = (0...rows.bytesize / 24).map { |i| rows.byteslice(24 * i, 24) }.reverse.join
File.binwrite("mixed.o", s)'
cat > far.s <<'END'
.section .debug_far,"",@progbits
.rept 200000
.quad _start
.long _start
.endr
.long _start + 0x7fffffff + 0x7fffffff
END
as -o far.o far.s
for o in many mixed; do
  ruby "$repo/scripts/nfld.rb" -o one $o.o --build-id --threads=1; ruby "$repo/scripts/nfld.rb" -o four $o.o --build-id --threads=4
  if cmp one four; then ok; else bad "$o: four processes write other bytes"; fi
  if [ -n "$native" ]; then
    "$repo/build/mrbbc-scripts/nfld" -o four $o.o --build-id --threads=4; if cmp one four; then ok; else bad "$o: the native build's processes write other bytes"; fi
  fi
done
# Sections that the native build copies, relocates and sums a run at a time (write_mapped): the build ID is CRuby's, whose
# sums are of the slice at once, with one process and with several
printf '.globl _start\n.text\n_start: ret\n' | as -o run0.o
for i in 1 2 3 4 5 6 7 8 9; do
  printf '.section .debug_runs,"",@progbits\n.rept %d\n.quad _start + %d\n.byte %d\n.endr\n' $((9000 * i)) $i $i | as -o run$i.o
done
ruby "$repo/scripts/nfld.rb" -o runs1 run?.o --build-id --threads=1
if [ -n "$native" ]; then
  for t in 1 4; do
    "$repo/build/mrbbc-scripts/nfld" -o runs2 run?.o --build-id --threads=$t; if cmp runs1 runs2; then ok; else bad "runs: the native build's sums ($t)"; fi
  done
  "$repo/build/mrbbc-scripts/nfld" -o runs2 run?.o --build-id --no-mmap-output-file; if cmp runs1 runs2; then ok; else bad "runs: the native build's sums (not mapped)"; fi
fi
says "the relocations of a split section" "same" ruby -e 'at = ->(f) { `nm #{f}`[/^(\h+) T _start/, 1].hex }
want = [at.("four") + 1, at.("four") + 2].pack("Q<V") * 200000
s = File.binread("four"); puts s.include?(want) ? "same" : "other"'
refuses "does not fit" --threads=4 many.o far.o
refuses "does not fit" --threads=1 many.o far.o
ruby "$repo/scripts/nfld.rb" -o /dev/null many.o; if [ -c /dev/null ]; then ok; else bad "-o /dev/null"; fi

# Equal strings of several files are one: by name, by a place inside one, at an alignment, in tables, in debug information
cat > str1.c <<'END'
#include <stdio.h>
extern const char *const table[]; const char *other(int i);
const char *const mine[] = {"a string of both", "only the first has this", "", "a long string of both files, for which gcc aligns the start"};
int main(void) {
  for (int i = 0; i < 4; i++) printf("%s|%s|%s\n", mine[i], table[i], other(i));
  puts("a string of both" + 9); puts(&"a long string of both files, for which gcc aligns the start"[7]);
#ifndef __clang__ // (which does not align it)
  printf("%d\n", (int)((unsigned long)"a long string of both files, for which gcc aligns the start" % 8));
#endif
#ifdef SAME
  printf("%d\n", mine[0] == table[0]);
#endif
  return 0;
}
END
cat > str2.c <<'END'
const char *const table[] = {"a string of both", "only the second has this", "", "a long string of both files, for which gcc aligns the start"};
const char *other(int i) { return i == 1 ? "a string of both" + 2 : i == 2 ? "\\n%d both" : "a long string of both files, for which gcc aligns the start"; }
END
cat > str3.s <<'END'
.section .rodata.str1.1,"aMS",@progbits,1
.string "a string of both"
.globl named
named: .string "named string"
.section .rodata.wide,"aMS",@progbits,4
.long 65, 0
.section .rodata.open,"aMS",@progbits,1
.ascii "no end"
.section .data.rel.ro,"aw"
.globl inside
inside: .quad named+6
.section .note.GNU-stack,"",@progbits
END
for flags in "-O2 -g" "-O1 -g -fPIC" "-O2 -g -gz" "-O2 -fno-pic -no-pie"; do same "strings $flags" gcc $flags -DSAME str1.c str2.c str3.s; done
if command -v clang > /dev/null; then clang -w -c -O2 -g -DSAME str1.c -o strc1.o && clang -w -c -O2 -g str2.c -o strc2.o && same "strings of clang" gcc strc1.o strc2.o str3.s; fi
gcc -g -O2 -c str1.c str2.c str3.s; gcc -o ref str1.o str2.o str3.o; gcc "${nfld[@]}" -o once str1.o str2.o str3.o; gcc "${nfld[@]}" -Wl,-O0 -o twice str1.o str2.o str3.o
# (once for each alignment that a file gives its strings, two on AArch64)
says "a string is there once" "$(grep -ao "a string of both" ref | wc -l | tr -d ' ') 3" sh -c 'echo $(for f in once twice; do grep -ao "a string of both" $f | wc -l; done)'
names() { readelf --debug-dump=info "$1" | sed -n 's/(indirect[^)]*)//; s/.*DW_AT_\(name\|producer\|comp_dir\) *://p' | sort; }
if [ "$(names once)" = "$(names twice)" ] && [ "$(names once | wc -l)" -gt 10 ]; then ok; else bad "debug names of merged strings"; fi
same_bytes str1.o str2.o str3.o
# (nearly all debug strings in one file: they are not looked at, those of the program still are)
ruby -e 'puts %(.section .debug_str,"MS",@progbits,1), (0...3000).map { |i| %(.string "a debug string, number #{i}") }' > strmany.s; as -o strmany.o strmany.s
gcc "${nfld[@]}" -o skewed str1.o str2.o str3.o strmany.o && says "strings of one large file" "$(./once)" ./skewed
if [ "$(names skewed)" = "$(names twice)" ]; then ok; else bad "debug names beside one large file"; fi

# --sysroot: -L=DIR and a script's absolute names are inside it
mkdir -p root/lib; echo 'int in_root = 1;' > in-root.c; gcc -c in-root.c && ar rcs root/lib/libreal.a in-root.o; echo 'GROUP ( /lib/libreal.a )' > root/lib/libscript.a
echo 'extern int in_root; void _start(void) { in_root++; }' > use-root.c; gcc -fno-pic -c use-root.c
ruby "$repo/scripts/nfld.rb" -o rooted use-root.o --sysroot="$work/root" -L=/lib -lscript && says "--sysroot" "in_root" sh -c "nm rooted | sed -n 's/.* D //p' | grep in_root"
echo 'V { extern "C++" { "f(int)"; }; };' > cxx.map; leaves 'extern "C++" is not supported' -shared --version-script=cxx.map in-root.o

# other compilers' own ways to call a linker, where they are installed: rustc (a cdylib has a version script), Go with cgo
if command -v rustc > /dev/null; then
  cat > r.rs <<'END'
use std::{collections::HashMap, panic, thread};
fn main() {
    let mut m = HashMap::new();
    for w in "a b a c".split(' ') { *m.entry(w).or_insert(0) += 1; }
    let sum: i32 = (0..4).map(|i| thread::spawn(move || i * i)).collect::<Vec<_>>().into_iter().map(|t| t.join().unwrap()).sum();
    panic::set_hook(Box::new(|_| {}));
    println!("{} {} {}", m["a"], sum, panic::catch_unwind(|| { panic!("boom") }).is_err());
}
END
  echo '#[no_mangle] pub extern "C" fn twice(x: i32) -> i32 { format!("{}", x).len() as i32 + x * 2 }' > rl.rs
  printf '#include <stdio.h>\nint twice(int); int main(void) { printf("%%d\\n", twice(21)); return 0; }\n' > userl.c
  rust=(-C linker=gcc -C "link-arg=-B$repo/scripts/nfld-bin")
  [ "$arch" != x86_64 ] || rust+=(-C link-self-contained=no) # (rustc's own lld, which other machines have not)
  rustc -O r.rs -o rprog "${rust[@]}" 2> err && says "a Rust program" "2 14 true" ./rprog || { bad "rustc"; head -5 err; }
  rustc --crate-type cdylib rl.rs -o librl.so "${rust[@]}" 2> err && gcc "${nfld[@]}" -o userl userl.c -L. -lrl -Wl,-rpath,'$ORIGIN' &&
    says "a Rust cdylib" "44" ./userl && says "what it exports" "twice" sh -c "nm -D --defined-only librl.so | sed 's/.* //'" || { bad "rustc --crate-type cdylib"; head -5 err; }
fi
if command -v go > /dev/null; then
  mkdir -p gomod gocache; cat > gomod/main.go <<'END'
package main

// static int add(int a, int b) { return a + b; }
import "C"
import "fmt"

func main() {
	c := make(chan int)
	go func() { c <- int(C.add(2, 3)) }()
	fmt.Println("go", <-c)
}
END
  echo 'module x' > gomod/go.mod
  (cd gomod && go build -ldflags "-linkmode=external -extldflags '-B $repo/scripts/nfld-bin'" -o ../goprog .) 2> err && says "a Go program with cgo" "go 5" ./goprog || { bad "go build"; head -5 err; }
fi

# -r: one object of several, which every linker takes
cat > rel.h <<'END'
template <class T> struct Seen { static int count; int n; Seen(int x) : n(x) { count += x; } ~Seen() { count--; } };
template <class T> int Seen<T>::count = 5;
extern thread_local int mine; extern int early; int other(int); int hidden() __attribute__((visibility("hidden")));
extern "C" int tentative(); extern "C" int maybe() __attribute__((weak));
END
cat > rel1.cpp <<'END'
#include "rel.h"
#include <cstdio>
#include <stdexcept>
static const char *text = "the same words";
int main() {
  Seen<int> a(3);
  try { other(-1); } catch (const std::runtime_error &e) { printf("%s ", e.what()); }
  int sum = other(4);
  printf("%d %d %d %d %d %s %d\n", sum, Seen<int>::count, mine, early, hidden(), text, tentative());
  return maybe ? 1 : 0;
}
END
cat > rel2.cpp <<'END'
#include "rel.h"
#include <stdexcept>
thread_local int mine = 7;
int early;
struct Order { Order(int n) { early = early * 10 + n; } };
__attribute__((init_priority(300))) static Order late(2);
__attribute__((init_priority(200))) static Order first(1);
const char *words = "the same words";
int hidden() { return 9; }
int other(int x) { Seen<int> s(x); if (x < 0) throw std::runtime_error("thrown"); mine++; return s.n + Seen<int>::count; }
END
printf 'int buffer[4]; int tentative(void) { buffer[1] += 6; return buffer[1] + (int)sizeof buffer; }\n' > relc.c
printf 'int buffer[4]; int unused_common[100];\n' > reld.c
[ -z "$native" ] || NFCXX_NFLD_BACKEND=mrbbc # (same_bytes, below, compares it with Ruby)
gcc -fcommon -O1 -c relc.c reld.c; rm -f librel.a; ar rcs librel.a relc.o
for cxx in g++ clang++; do
  command -v $cxx > /dev/null || continue
  for flags in "-O0 -fPIC" "-O2 -g -fPIC -ffunction-sections" "-O1 -g -gz -fPIC"; do
    # shellcheck disable=SC2086
    $cxx $flags -c rel1.cpp rel2.cpp || { bad "-r: $cxx $flags: compile"; continue; }
    $cxx -o relprog rel1.o rel2.o relc.o && want=$(./relprog) || { bad "-r: $cxx $flags: the reference"; continue; }
    $cxx "${nfld[@]}" -r -o rel.o rel1.o rel2.o reld.o -L. -Wl,-lrel || { bad "-r: $cxx $flags"; continue; }
    # (an old readelf does not know all that the compiler writes: what it says of GNU ld's own output is no fault of this one's)
    $cxx -r -o relsys.o rel1.o rel2.o reld.o -L. -Wl,-lrel; readelf -aW relsys.o 2>&1 > /dev/null | sort -u > known.txt
    says "-r: $cxx $flags: readelf's warnings" "" sh -c 'readelf -aW rel.o 2>&1 > /dev/null | sort -u | comm -13 known.txt -'
    $cxx "${nfld[@]}" -r -o again.o rel.o || bad "-r: of its own output" # (one object goes through as it is)
    for by in "" "${nfld[*]}" -fuse-ld=lld -fuse-ld=gold "${nfld[*]} -static" "${nfld[*]} -Wl,--gc-sections"; do
      [ "$by" != -fuse-ld=lld ] || command -v ld.lld > /dev/null || continue
      [ "$by" != -fuse-ld=gold ] || command -v ld.gold > /dev/null || continue
      for o in rel.o again.o; do
        # shellcheck disable=SC2086
        $cxx $by -o relprog $o && says "-r: $cxx $flags, then '$by' of $o" "$want" ./relprog || bad "-r: $cxx $flags, then '$by'"
      done
    done
    says "-r: a stripped one has no debug sections" "0" sh -c "$cxx ${nfld[*]} -r -Wl,-S -o rels.o rel1.o rel2.o && readelf -SW rels.o | grep -c '[.]debug_'"
  done
done
says "-r: commons stay" "COM" sh -c "readelf -sW rel.o 2> /dev/null | awk '\$8 == \"unused_common\" { print \$7 }'"
says "-r: a weak reference stays one" "w maybe" sh -c "nm rel.o | sed -n 's/^ *//;/maybe/p'"
says "-r: names with versions stay" "f@@V1" sh -c "echo '__asm__(\".symver g, f@@@V1\"); void g(void) {}' | gcc -xc -fPIC -c -o relv.o - && gcc ${nfld[*]} -r -o relw.o relv.o && nm relw.o | sed -n 's/.* \(f@.*\)/\1/p'"
export NFCXX_NFLD_BACKEND=ruby
same_bytes -r rel1.o rel2.o reld.o -L. -Wl,-lrel
refuses "-r with -shared" -r -shared rel1.o
leaves "-r with --gc-sections" -r --gc-sections rel1.o
gcc -shared -fPIC -o relso.so relc.c; refuses "a shared library in a -r link" -r rel1.o relso.so
refuses "duplicate symbol main" -r rel1.o rel.o

# 0xff00 sections or more: their number and the symbols' sections are beside the header and the symbol table
if [ "$arch" = aarch64 ]; then
  awk 'BEGIN { n = 33000; print ".text\n.globl _start\n_start:\n  bl f0\n  bl f32999\n  adrp x0, v32999\n  ldr w0, [x0, #:lo12:v32999]\n  mov x8, #93\n  svc #0";
    for (i = 0; i < n; i++) printf ".section .text.f%d,\"ax\"\n.globl f%d\nf%d: adrp x0, local%d\n  ret\n.section .data.v%d,\"aw\"\n.globl v%d\nv%d: .long %d\nlocal%d: .long 0\n", i, i, i, i, i, i, i, i == n - 1 ? 42 : i, i }' > many.s
else
  awk 'BEGIN { n = 33000; print ".text\n.globl _start\n_start:\n  call f0\n  call f32999\n  mov v32999(%rip), %edi\n  mov $60, %eax\n  syscall";
  for (i = 0; i < n; i++) printf ".section .text.f%d,\"ax\"\n.globl f%d\nf%d: lea local%d(%%rip), %%rax\n  ret\n.section .data.v%d,\"aw\"\n.globl v%d\nv%d: .long %d\nlocal%d: .long 0\n", i, i, i, i, i, i, i, i == n - 1 ? 42 : i, i }' > many.s
fi
as many.s -o many.o
says "an object of more than 65279 sections" 42 sh -c "ruby '$repo/scripts/nfld.rb' -o new many.o && ./new; echo \$?"
says "... with --gc-sections" 42 sh -c "ruby '$repo/scripts/nfld.rb' --gc-sections -u _start -o new many.o && ./new; echo \$?"
leaves "-r: more than 65279 sections" -r many.o

# an interrupted deflate of CRuby's zlib is made again, also where closing its stream is an error (zlib before 1.3)
says "an interrupted deflate" "codec retry: ok" ruby "$here/codec_retry.rb"

# debug sections compressed with zstd (when the compiler and assembler make them)
if command -v zstd > /dev/null; then
  says "the zstd decompressor" "zstd: 119 round trips, 0 bad" ruby "$here/zstd.rb"
fi
echo '#include <stdio.h>
int main(void) { puts("zstd"); return 0; }' > zs.c
if gcc -g -gz=zstd -c zs.c -o zs.o 2> /dev/null && readelf -t zs.o | grep -q ZSTD; then
  if gcc "${nfld[@]}" -no-pie -o new zs.o; then
    says "-gz=zstd" zstd ./new
    says "-gz=zstd: the lines" "zs.c:2" sh -c "addr2line -e new \$(nm new | awk '/ T main$/{print \$1}') | sed 's/.*\///'"
  else
    bad "-gz=zstd: the link"
  fi
fi

# -z pack-relative-relocs: the relative relocations in .relr.dyn, when the C library can apply them (it names the version
# GLIBC_ABI_DT_RELR); else they stay in .rela.dyn. Tables of pointers, far apart and at an odd address.
{ echo '#include <stdio.h>'; echo 'static int y[500]; int *tab[] = {'; for i in $(seq 0 499); do echo "y+$i,"; done; echo '};'
  cat <<'END'
struct __attribute__((packed)) Odd { char c; int *p; } odd = {1, y + 7};
struct Far { int *a; long gap[100]; int *b[3]; } far = {y, {0}, {y + 1, y + 2, y + 3}};
int main(void) {
  int wrong = 0;
  for (int i = 0; i < 500; i++) wrong += tab[i] != y + i;
  printf("%d %d %d %d\n", wrong, odd.p == y + 7, far.a == y, far.b[2] == y + 3);
  return 0;
}
END
} > relr.c
knows_relr=$(readelf -W -V "$(gcc -print-file-name=libc.so.6)" | grep -c 'GLIBC_ABI_DT_RELR')
modes="-pie -no-pie"; [ "$knows_relr" != 0 ] && modes="$modes -static-pie"
gcc -O1 -fPIE -c relr.c || bad "compile relr.c"
# (not against the system's ld: GNU ld packs them also for a C library that cannot apply them, and its program fails)
for mode in $modes; do
  gcc "${nfld[@]}" $mode -Wl,-z,pack-relative-relocs -o new relr.o && says "pack-relative-relocs $mode" "0 1 1 1" ./new
done
gcc "${nfld[@]}" -pie -Wl,-z,pack-relative-relocs -o new relr.o
says "pack-relative-relocs: .relr.dyn when the C library knows it" "$((knows_relr != 0))" sh -c "readelf -W -S new | grep -c '\.relr\.dyn '"
gcc "${nfld[@]}" -pie -Wl,-z,nopack-relative-relocs -o new relr.o
says "nopack-relative-relocs" "0" sh -c "readelf -W -S new | grep -c '\.relr\.dyn '"
gcc "${nfld[@]}" -pie -Wl,--pack-dyn-relocs=relr -o new relr.o
says "--pack-dyn-relocs=relr" "$((knows_relr != 0))" sh -c "readelf -W -S new | grep -c '\.relr\.dyn '"
gcc "${nfld[@]}" -pie -Wl,-z,pack-relative-relocs -Wl,--pack-dyn-relocs=none -o new relr.o
says "--pack-dyn-relocs=none" "0" sh -c "readelf -W -S new | grep -c '\.relr\.dyn '"

# --dependency-file: every file that was read, as GNU ld writes them
echo 'int dep_a(void) { return 3; }' > dep_a.c; echo 'int dep_a(void); void _start(void) { dep_a(); }' > dep_m.c
gcc -c -fno-pic dep_a.c dep_m.c && ar rcs libdep.a dep_a.o
ruby "$repo/scripts/nfld.rb" -static dep_m.o libdep.a -o dep_out --dependency-file=dep.new && ld -static dep_m.o libdep.a -o dep_out --dependency-file=dep.ref
if cmp -s dep.ref dep.new; then ok; else bad "--dependency-file differs from GNU ld's"; diff dep.ref dep.new | head; fi
echo '{ dep_a; };' > dep.list; echo 'INPUT(libdep.a)' > dep.ld
ruby "$repo/scripts/nfld.rb" -static dep_m.o dep.ld -o dep_out --dynamic-list=dep.list -dependency-file dep.new
says "--dependency-file: scripts and option files" "4" sh -c "grep -c -E '^(dep_m\.o|dep\.ld|libdep\.a|dep\.list):$' dep.new"

# --icf: equal functions become one; with safe, not those whose addresses are used (by another file, or by their own code)
cat > icf.cc <<'END'
#include <cstdio>
#include <stdexcept>
#define F __attribute__((noinline))
extern "C" {
F int add1(int x) { return x * 7 + 3; }
F int add2(int x) { return x * 7 + 3; }
F int taken1(int x) { return x * 9 + 1; }
F int taken2(int x) { return x * 9 + 1; }
F int ra(int x) { return x <= 0 ? 0 : ra(x - 1) + 2; }
F int rb(int x) { return x <= 0 ? 0 : rb(x - 1) + 2; }
F int d1(int x) { return x + 100; }
F int d2(int x) { return x + 200; }
F int e1(int x) { return d1(x) + 1; }
F int e2(int x) { return d2(x) + 1; }
}
F void boom(int x) { if (x > 0) throw std::runtime_error("x"); }
F int catch1(int x) { try { boom(x); } catch (std::exception &) { return 1; } return 0; }
F int catch2(int x) { try { boom(x); } catch (std::exception &) { return 2; } return 0; }
int (*volatile p1)(int) = taken1;
int (*volatile p2)(int) = taken2;
void *get1(), *get2();
int main(int argc, char **) {
  printf("%d %d %d %d %d %d %d %d %d\n", add1(argc), add2(argc), ra(argc + 3), rb(argc + 3), e1(argc), e2(argc), catch1(argc),
         catch2(argc), get1() != get2());
  printf("%d\n", p1 != p2);
}
END
echo 'static __attribute__((noinline)) void *self() { return (void *)&self; } void *get1() { return self(); }' > self1.cc
sed 's/get1/get2/' self1.cc > self2.cc
icf_flags="-O2 -ffunction-sections -fno-optimize-sibling-calls -fno-ipa-icf -fno-inline"
g++ $icf_flags -c icf.cc self1.cc self2.cc || bad "compile icf.cc"
for mode in -pie -static; do
  for icf in safe all; do
    distinct=1; [ $icf = all ] && distinct=0
    if g++ "${nfld[@]}" $mode -o new icf.o self1.o self2.o -Wl,--icf=$icf,--print-icf-sections 2> icf.said; then
      says "--icf=$icf $mode" "10 10 8 8 102 202 1 2 $distinct
$distinct" ./new
      says "--icf=$icf $mode folds equal functions" "2" sh -c "grep -c -E 'section \.text\.(add2|rb) ' icf.said"
      says "--icf=$icf $mode keeps unequal ones" "0" sh -c "grep -c -E 'section \.text\.(d2|e2|_Z6catch2i) ' icf.said"
    else
      bad "link with --icf=$icf $mode"; head -5 icf.said
    fi
  done
done

# ---- smaller options that builds pass ----
cat > small.c <<'END'
#include <stdio.h>
int kept_data = 3;
void myinit(void) { puts("init"); }
void myfini(void) { puts("fini"); }
int visible(void) { return 1; }
__attribute__((weak)) int soft(void) { return 2; }
int caller(void) { return visible() + soft(); }
int main(void) { printf("%d\n", caller() + kept_data); return 0; }
END
gcc -O2 -fPIC -fno-inline -c small.c || bad "compile small.c"
same "--init and --fini" gcc -no-pie small.o -Wl,--init=myinit,--fini=myfini
says "--require-defined, present" "" gcc "${nfld[@]}" -o small small.o -Wl,--require-defined=visible
says "--require-defined, missing" "" sh -c "! gcc ${nfld[*]} -o small small.o -Wl,--require-defined=nowhere 2> said && grep -q 'nfld: .*nowhere' said"
says "--trace-symbol" "1" sh -c "gcc ${nfld[*]} -o small small.o -Wl,-y,caller | grep -c 'small.o: definition of caller'"
printf 'main\n' > keep.txt
says "--retain-symbols-file" "main" sh -c "gcc ${nfld[*]} -o small small.o -Wl,--retain-symbols-file=keep.txt && nm small | awk '{print \$3}'"
gcc "${nfld[@]}" -shared -o small.so small.o -Wl,-f,aux.so,--audit=a.so,-P,d.so,--spare-dynamic-tags=3 || bad "link with auxiliary and audit entries"
says "auxiliary, audit and depaudit entries" "3" sh -c "readelf -dW small.so | grep -c -E '(AUXILIARY|AUDIT|DEPAUDIT).*(aux|a|d)\.so'"
dynamic_size() { echo $((16#$(readelf -SW "$1" | grep ' \.dynamic ' | sed 's/.*DYNAMIC *//' | awk '{print $3}'))); }
gcc "${nfld[@]}" -shared -o plain.so small.o -Wl,-f,aux.so,--audit=a.so,-P,d.so || bad "link without spare tags"
says "--spare-dynamic-tags" "48" echo $(($(dynamic_size small.so) - $(dynamic_size plain.so)))
gcc "${nfld[@]}" -shared -o filter.so small.o -Wl,-F,real.so || bad "link with -F"
says "-F" "1" sh -c "readelf -dW filter.so | grep -c 'FILTER.*real.so'"
gcc "${nfld[@]}" -o small small.o "-Wl,--package-metadata=%7B%22type%22:%22deb%22%7D" || bad "link with --package-metadata"
says "--package-metadata" "1" sh -c "readelf -nW small | grep -c -E 'FDO|7b2274797065223a2264656222'"
says "--package-metadata's text" "1" sh -c "grep -a -c '{\"type\":\"deb\"}' small"
for flag in -Bsymbolic-non-weak -Bsymbolic-non-weak-functions; do
  gcc "${nfld[@]}" -shared -o small.so small.o "-Wl,$flag" || bad "link with $flag"
  says "$flag keeps only the weak name interposable" "soft" sh -c "readelf -rW small.so | grep -o -E ' (visible|soft) ' | tr -d ' '"
done
gcc "${nfld[@]}" -o small small.o -Wl,--dynamic-list-data || bad "link with --dynamic-list-data"
says "--dynamic-list-data exports data" "1" sh -c "nm -D small | grep -c ' kept_data'"
gcc "${nfld[@]}" -no-pie -o small small.o -Wl,-w,--no-icf,--stats,--perf,--no-color-diagnostics,--no-warn-common,--warn-once,--sort-section,-z,nodump,-z,norewrite-endbr || bad "options that ask for nothing else"
says "the program linked with them" "6" ./small

# ---- --start-lib, --undefined-glob, the order of sections, --unique, -z nocopyreloc ----
echo 'int used(void) { return 4; }' > lib_used.c
echo 'int unused(void) { return 5; }' > lib_unused.c
echo 'int plugin_a(void) { return 1; }' > lib_plug.c
echo 'int used(void); int main(void) { return used() - 4; }' > lib_main.c
gcc -c lib_used.c lib_unused.c lib_plug.c lib_main.c && ar rcs libplug.a lib_plug.o || bad "compile the --start-lib objects"
gcc "${nfld[@]}" -o lazy lib_main.o -Wl,--start-lib lib_used.o lib_unused.o -Wl,--end-lib || bad "link with --start-lib"
says "--start-lib reads what is needed only" "used" sh -c "./lazy && nm lazy | grep -o -w -E 'used|unused'"
gcc "${nfld[@]}" -o glob lib_main.o lib_used.o -L. -lplug '-Wl,--undefined-glob=plugin_*,--gc-sections' || bad "link with --undefined-glob"
says "--undefined-glob reads and keeps the members" "plugin_a" sh -c "nm glob | grep -o -w plugin_a"
printf 'int f%s(void) { return %s; }\n' 1 1 2 2 3 3 4 4 > order.c
echo 'int main(void) { return 0; }' >> order.c
gcc -O2 -ffunction-sections -c order.c || bad "compile order.c"
order() { gcc "${nfld[@]}" -o order order.o "$@" && nm -n order | awk '$3 ~ /^f[1-4]$/ { printf "%s", $3 }'; }
says "the order as it is" "f1f2f3f4" order
says "--reverse-sections" "f4f3f2f1" order -Wl,--reverse-sections
first=$(order -Wl,--shuffle-sections=7)
says "--shuffle-sections with a seed is the same each time" "$first" order -Wl,--shuffle-sections=7
says "--shuffle-sections keeps them all" "4" sh -c "echo $first | grep -o 'f[1-4]' | sort -u | wc -l"
gcc "${nfld[@]}" -o order order.o '-Wl,--unique=.text.f*' || bad "link with --unique"
says "--unique" "4" sh -c "readelf -SW order | grep -c ' \.text\.f[1-4] '"
says "the program with them runs" "" ./order
printf '#include <stdio.h>\nint main(void) { fputs("x", stdout); return 0; }\n' > copy.c
gcc -fno-pie -c copy.c || bad "compile copy.c"
says "-z nocopyreloc" "" sh -c "! gcc ${nfld[*]} -no-pie -o copy copy.o -Wl,-z,nocopyreloc 2> said && grep -q 'copy relocation' said"

echo "nfld options: $pass passed, $fail failed"
[ "$fail" = 0 ]
