#!/usr/bin/env bash
# nfld for macOS on arm64 (scripts/nfld-macho.rb, docs/notes/nfld.md): programs, dynamic libraries and bundles linked by it and by
# Apple's ld do the same; Apple's tools find nothing wrong with what it makes; what it does not take is an error; the native build,
# when it is fresh, writes the same bytes as Ruby.   bash tests/nfld/macos.sh
# NFLD_REQUIRE_NATIVE=1: a missing native build is a failure.
set -u
here=$(cd "$(dirname "$0")" && pwd -P); repo=$(cd "$here/../.." && pwd -P)
[ "$(uname -sm)" = "Darwin arm64" ] || { echo "nfld for macOS: skipped (macOS on arm64 only)"; exit 0; }
work=$(mktemp -d "${TMPDIR:-/tmp}/nfld.XXXXXX"); trap 'rm -rf "$work"' EXIT
cd "$work" || exit 1
work=$(pwd -P)
pass=0; fail=0
ok() { pass=$((pass + 1)); }
bad() { fail=$((fail + 1)); echo "FAIL $*"; }
export NFCXX_NFLD_BACKEND=ruby
nfld=(-B "$repo/scripts/nfld-bin")
says() { # NAME EXPECTED COMMAND...: a command's output
  local name=$1 want=$2 got; shift 2
  got=$("$@" 2>&1); if [ "$got" = "$want" ]; then ok; else bad "$name: [$got], expected [$want]"; fi
}
# what Apple's tools say of a file: nothing
sound() {
  local f; for f; do
    says "$f: dyld_info" "" sh -c "dyld_info -validate_only '$f' 2>&1 | grep -v '^$f' | grep ."
    says "$f: codesign" "" codesign -v --strict "$f"
    says "$f: unwinddump, nm, otool" "" sh -c "{ xcrun unwinddump '$f'; nm -m '$f'; otool -lIv '$f'; } 2>&1 > /dev/null"
  done
}
# same NAME DRIVER OPTIONS...: linked by Apple's ld and by nfld, the two do the same
same() {
  local name=$1 driver=$2; shift 2
  "$driver" -o ref "$@" || { bad "$name: Apple's ld"; return; }
  "$driver" "${nfld[@]}" -o new "$@" || { bad "$name: nfld"; return; }
  ./ref > ref.out 2>&1; local want=$?
  ./new > new.out 2>&1; local got=$?
  if [ "$want" = "$got" ] && cmp -s ref.out new.out; then ok; else bad "$name: exit $got, expected $want"; diff ref.out new.out | head -5; fi
  sound new
}
sdk=$(xcrun --show-sdk-path)
base=(-arch arm64 -platform_version macos 13.0 "$(xcrun --show-sdk-version)" -syslibroot "$sdk")
fails() { # STATUS MESSAGE ARGS...: an error with this text and no output file
  local status=$1 want=$2; shift 2
  rm -f e; ruby "$repo/scripts/nfld.rb" "${base[@]}" -o e "$@" > err 2>&1; local rc=$?
  if [ "$rc" = "$status" ] && [ ! -e e ] && grep -qF -- "$want" err; then ok; else bad "nfld $*: exit $rc, expected $status: $want"; head -3 err; fi
}
refuses() { fails 1 "$@"; }
leaves() { fails 3 "$@"; }
. "$repo/scripts/nfcxx-mrbbc-fresh.sh"
native=""; nfcxx_mrbbc_fresh "$repo" "$repo/build/mrbbc-scripts/nfld" && native=1
same_bytes() { # what the native build writes is what Ruby does
  if [ -z "$native" ]; then
    [ -z "${NFLD_REQUIRE_NATIVE:-}" ] || bad "no fresh native build (bundle exec ruby scripts/setup-mrbbc-scripts.rb --script=nfld)"
    return
  fi
  rm -f out ruby.out
  clang++ "${nfld[@]}" -o out "$@" && mv out ruby.out
  NFCXX_NFLD_BACKEND=mrbbc clang++ "${nfld[@]}" -o out "$@"
  if cmp ruby.out out; then ok; else bad "the native build writes other bytes ($*)"; fi
}

# ---- C++: two files with an inline function, constants and strings in common, a library, a program that uses it
cat > share.h <<'END'
#pragma once
#include <cstdio>
#include <stdexcept>
#include <string>
struct Error : std::runtime_error { using std::runtime_error::runtime_error; ~Error() override; int code = 7; };
struct Shape { virtual ~Shape(); virtual int area() const = 0; };
struct Square : Shape { int side; Square(int n) : side(n) {} int area() const override { return side * side; } };
inline int next_number() { static int n = 100; return ++n; }
inline thread_local int inline_tls = 3;
template <class T> T total(T x) { static T sum; return sum += x; }
extern int lib_data; extern thread_local int lib_tls; int lib_call(int); void lib_throw(int); int lib_area(const Shape &); int lib_next();
int *lib_tls_address(); extern const char *const lib_table[]; int lib_weak(); typedef int (*Fn)(int); Fn lib_pointer();
__attribute__((visibility("hidden"))) int hidden_twice(int); extern "C" __attribute__((weak)) int replaceable(int);
END
cat > lib.cpp <<'END'
#include "share.h"
Error::~Error() {} Shape::~Shape() {}
int lib_data = 11; thread_local int lib_tls = 5; static thread_local int zero_tls; static int local_data[3] = {1, 2, 3}; static int zeros[300];
const char *const lib_table[] = {"one", "a string of both", "three"};
int hidden_twice(int x) { return 2 * x; }
extern "C" int replaceable(int x) { return x + 1; }
int lib_call(int x) { zeros[x] += x; return hidden_twice(x) + local_data[x % 3] + zeros[x] + ++zero_tls; }
void lib_throw(int x) { if (x > 1) throw Error("thrown by the library"); throw x; }
int lib_area(const Shape &s) { return s.area() + total(1); }
int lib_next() { return next_number(); }
int *lib_tls_address() { return &inline_tls; } int lib_weak() { return replaceable(1); } Fn lib_pointer() { return lib_call; }
END
cat > main.cpp <<'END'
#include "share.h"
#include <algorithm>
#include <iostream>
#include <map>
#include <thread>
#include <vector>
struct Early { Early() { puts("early"); } ~Early() { puts("late"); } } early;
__attribute__((constructor(101))) static void first() { puts("first"); }
const char *text = "a string of both"; static const double pi = 3.14159; int commons[50]; extern int other_file(int);
long long wide_constant(double d) { return (long long)(d * 1e10 + 0.123456789); }
#ifdef REPLACE
extern "C" int replaceable(int x) { return x + 1000; }
#endif
int main(int argc, char **argv) {
  try { lib_throw(1); } catch (int n) { printf("int %d\n", n); }
  try { lib_throw(2); } catch (const Error &e) { printf("%s %d\n", e.what(), e.code); }
  try { std::vector<int>().at(3); } catch (const std::exception &e) { puts("at"); }
  Square s(4); Shape *shape = new Square(5);
  printf("%d %d %d\n", lib_area(s), lib_area(*shape), total(1)); delete shape;
  int a = next_number(), b = lib_next(), c = next_number(); printf("%d %d %d\n", a, b, c);
  lib_data += 1; lib_tls += 1; inline_tls += 1;
  printf("%d %d %d %d\n", lib_data, lib_tls, inline_tls, lib_tls_address() == &inline_tls);
  std::thread t([] { lib_tls += 10; printf("thread %d %d\n", lib_tls, inline_tls); }); t.join();
  printf("%s %s %d\n", lib_table[1], text, lib_call(3) + lib_pointer()(4)); printf("%d\n", lib_pointer() == lib_call);
  std::map<std::string, double> m{{"x", 1.5}, {"y", pi}}; for (auto &kv : m) std::cout << kv.first << "=" << kv.second << " "; std::cout << std::endl;
  printf("%d %lld %d %d\n", lib_weak(), wide_constant(2.5), commons[argc], other_file(20));
  std::vector<std::string> v{"b", "c", "a"}; std::sort(v.begin(), v.end()); std::cout << v[0] << v[1] << v[2] << "\n";
  return argc == 1 ? 3 : 0;
}
END
cat > other.cpp <<'END'
#include "share.h"
static int calls = 40; static int step(int x) { return x + calls++; } int (*steps[])(int) = {step, step};
int other_file(int x) { try { if (x > 5) throw std::out_of_range("a string of both"); } catch (std::exception &e) { x += e.what()[0]; } return steps[x & 1](x) + next_number(); }
END
cxx="clang++ -std=c++17"
for flags in "-O0 -g" "-O2" "-Os -ffunction-sections" "-O1 -femit-dwarf-unwind=always" "-O2 -fvisibility=hidden -fvisibility-inlines-hidden"; do
  for f in lib main other; do $cxx $flags -c $f.cpp -o $f.o || bad "compile $f.cpp $flags"; done
  same "one program, $flags" clang++ main.o other.o lib.o
  same "one program, $flags -dead_strip" clang++ -Wl,-dead_strip main.o other.o lib.o
  rm -f libarch.a; ar rcs libarch.a lib.o other.o
  same "an archive, $flags" clang++ main.o -L. -larch
done
says "-dead_strip drops what nothing uses" "1" sh -c '[ $(nm new | wc -l) -le $(nm ref | wc -l) ] && echo 1'
mkdir -p by-sys by-new
for flags in "-O0" "-O2" "-O2 -DREPLACE"; do
  for f in lib main other; do $cxx $flags -c $f.cpp -o $f.o || bad "compile $f.cpp $flags"; done
  clang++ -shared -install_name @rpath/libsh.dylib -o by-sys/libsh.dylib lib.o || bad "Apple's ld: libsh.dylib"
  clang++ "${nfld[@]}" -shared -install_name @rpath/libsh.dylib -o by-new/libsh.dylib lib.o || bad "nfld: libsh.dylib"
  sound by-new/libsh.dylib
  clang++ -o ref main.o other.o -Lby-sys -lsh -Wl,-rpath,@loader_path/by-sys && ./ref > ref.out 2>&1
  for lib in sys new; do for linker in sys new; do
    with=(); [ $linker = new ] && with=("${nfld[@]}")
    rm -f prog; clang++ ${with[@]+"${with[@]}"} -o prog main.o other.o -Lby-$lib -lsh -Wl,-rpath,@loader_path/by-$lib; ./prog > new.out 2>&1; rc=$?
    if [ $rc = 3 ] && cmp -s ref.out new.out; then ok; else bad "$flags: library by $lib, program by $linker: exit $rc"; diff ref.out new.out | head -5; fi
  done; done
  sound prog
done
tables() { dyld_info -exports -imports -linked_dylibs "$1" | sed -e "s|^$1.*||" -e 's/^ *0x[0-9A-Fa-f]* *//' -e /loader_path/d | grep . | sort; }
tables ref > ref.tables; tables prog > new.tables; says "the program's names, those it uses and its libraries" "" diff ref.tables new.tables
tables by-sys/libsh.dylib > ref.tables; tables by-new/libsh.dylib > new.tables; says "the library's" "" diff ref.tables new.tables
says "its flags" "$(otool -hv ref | tail -1 | tr -s ' ' | cut -d' ' -f9-)" sh -c "otool -hv prog | tail -1 | tr -s ' ' | cut -d' ' -f9-"

# ---- C: a constant of each size, an alias, commons, differences, sections of its own, weak and absent names
cat > part.c <<'END'
#include <stdio.h>
#include <stdint.h>
int tentative[40]; long tentative_too; extern int maybe(void) __attribute__((weak_import)); extern int alias_name(int);
__attribute__((used, section("__DATA,__mine"))) static int mine1 = 3; __attribute__((used, section("__DATA,__mine"))) static int mine2 = 4;
extern int start_mine __asm("section$start$__DATA$__mine"), stop_mine __asm("section$end$__DATA$__mine");
extern char text_start __asm("segment$start$__TEXT"); extern const struct mach_header_64 *dso __asm("___dso_handle"); extern int _mh_execute_header;
struct { char c; char pad[7]; const char *p; const char *inside; } both = {'x', {0}, "text of part", &"text of part"[5]};
__attribute__((aligned(4096))) char page_aligned[8] = "aligned"; static float f4 = 1.25f; double d8(void) { return 2.5e-7; } __int128 big(void) { return (__int128)1 << 100 | 5; }
int switcher(int x) { switch (x) { case 0: return 10; case 1: return 22; case 2: return 31; case 3: return 47; case 4: return 50; case 5: return 69; default: return 0; } }
int original(int x) { return x * 3; }
int main(int argc, char **argv) {
  int n = 0; for (int *p = &start_mine; p < &stop_mine; p++) n = n * 10 + *p;
  printf("%d %d %ld %d\n", n, tentative[39], tentative_too, alias_name(5));
  printf("%s %s %s %d %g %g %d\n", both.p, both.inside, page_aligned, (int)((uintptr_t)page_aligned & 4095), f4, d8(), (int)(big() >> 100));
  printf("%d %d %d %d\n", switcher(argc + 2), &text_start == (char *)&_mh_execute_header, (char *)&dso == (char *)&_mh_execute_header, maybe != 0);
  return 0;
}
END
echo 'int tentative[30]; long tentative_too = 8;' > part2.c
clang -O1 -fcommon -c part.c part2.c
same "C" clang part.o part2.o -Wl,-alias,_original,_alias_name -Wl,-U,_maybe
says "a map" "1" sh -c "clang ${nfld[*]} part.o part2.o -Wl,-alias,_original,_alias_name -Wl,-U,_maybe -Wl,-map,map.txt -o new && grep -c '_switcher\$' map.txt"
echo 'extern int absent(int); int plug(int x) { return absent(x) + 1; }' > plug.c; clang -c plug.c
cat > host.c <<'END'
#include <dlfcn.h>
#include <stdio.h>
int absent(int x) { return x * 100; }
int main(int argc, char **argv) { void *h = dlopen(argv[1], RTLD_NOW); if (!h) { puts(dlerror()); return 1; } printf("%d\n", ((int (*)(int))dlsym(h, "plug"))(4)); return 0; }
END
clang "${nfld[@]}" -o host host.c && clang "${nfld[@]}" -bundle -undefined dynamic_lookup -o plug.bundle plug.o && says "a bundle that finds the program's names" "401" ./host plug.bundle
clang "${nfld[@]}" -bundle -bundle_loader ./host -o plug.bundle plug.o && says "-bundle_loader" "401" ./host plug.bundle
sound plug.bundle host
says "-bundle_loader: whose name it is" "1" sh -c "nm -m plug.bundle | grep -c '_absent (from executable)'"

# ---- Objective-C
cat > objc.m <<'END'
#import <Foundation/Foundation.h>
@protocol Doubling - (int)twice; @end
@interface Counter : NSObject <Doubling> @property int x; @end
@implementation Counter - (int)twice { return self.x * 2; } - (void)dealloc { puts("gone"); } @end
int main(void) {
  @autoreleasepool {
    Counter *a = [Counter new]; a.x = 21; [a setValue:@5 forKey:@"x"];
    NSString *s = [NSString stringWithFormat:@"%d %@", a.twice, @{@"k" : @[ @1, @2 ]}[@"k"][1]]; puts(s.UTF8String);
    @try { [@[] objectAtIndex:1]; } @catch (NSException *e) { puts("caught"); }
    int (^block)(int) = ^(int n) { return n + a.x; }; printf("%d %d\n", block(1), [a conformsToProtocol:@protocol(Doubling)]);
  }
}
END
printf '#import <Foundation/Foundation.h>\n@interface NSString (Mine) - (int)mine; @end\n@implementation NSString (Mine) - (int)mine { return (int)self.length; } @end\n' > category.m
printf '#import <Foundation/Foundation.h>\n@interface NSString (Mine) - (int)mine; @end\nint main(void) { @autoreleasepool { printf("%%d\\n", [@"abc" mine]); } }\n' > usecat.m
clang -fobjc-arc -O1 -c objc.m category.m usecat.m; rm -f libcat.a; ar rcs libcat.a category.o
same "Objective-C" clang objc.o -framework Foundation
same "a category of an archive, -ObjC" clang usecat.o -L. -lcat -ObjC -framework Foundation

# ---- options
cat > exp.c <<'END'
int seen(void) { return 1; } int seen_too(void) { return 2; } int other(void) { return 3; }
END
clang -c exp.c; printf '# names\n_seen*\n' > names
exported() { clang "${nfld[@]}" -shared -o e.dylib exp.o "$@" && dyld_info -exports e.dylib | awk '/0x/ { printf "%s ", $2 }'; }
says "-exported_symbols_list" "_seen _seen_too " exported -Wl,-exported_symbols_list,names
says "-unexported_symbol" "_other _seen " exported -Wl,-unexported_symbol,_seen_too
clang "${nfld[@]}" -shared -install_name /a/libe.dylib -current_version 3.2.1 -compatibility_version 2 -Wl,-rpath,/r1 -Wl,-rpath,/r2 -o e.dylib exp.o
says "a library's name and versions" "/a/libe.dylib 3.2.1 2.0.0 /r1 /r2" sh -c 'otool -l e.dylib | awk "/cmd LC_/ { id = \$2 } id == \"LC_ID_DYLIB\" && / name / { n = \$2 } id == \"LC_ID_DYLIB\" && /version/ { n = n \" \" \$3 } / path / { n = n \" \" \$2 } END { print n }"'
clang "${nfld[@]}" -o e part.o part2.o -Wl,-alias,_original,_alias_name -Wl,-U,_maybe -Wl,-headerpad_max_install_names -Wl,-stack_size,0x200000 -Wl,-sectcreate,__TEXT,__names,names
says "-stack_size" "2097152" sh -c "otool -l e | awk '/stacksize/ { print \$2 }'"
says "-sectcreate" "# names _seen*" sh -c "segedit e -extract __TEXT __names /dev/stdout | tr '\n' ' ' | sed 's/ \$//'"
install_name_tool -add_rpath /some/long/path/that/needs/room e 2> /dev/null && says "a header with room, signed again" "0" sh -c './e > /dev/null; echo $?' || bad "install_name_tool"
clang "${nfld[@]}" -o e part.o part2.o -Wl,-alias,_original,_alias_name -Wl,-U,_maybe -Wl,-x && says "-x: no local symbols" "0" sh -c "nm e | grep -c ' [tds] '"; cp e e1
clang "${nfld[@]}" -o e part.o part2.o -Wl,-alias,_original,_alias_name -Wl,-U,_maybe -Wl,-x; says "the same inputs, the same bytes" "" cmp e e1
strip -x -o stripped by-new/libsh.dylib 2> /dev/null && codesign -v stripped && ok || bad "strip"
says "the oldest system it runs on" "11.0" sh -c "clang -mmacosx-version-min=11.0 ${nfld[*]} -o e host.c && otool -l e | awk '/minos/ { print \$2 }'; ./e x > /dev/null"

# ---- debug information: found by dsymutil through the debug map, functions, lines and variables
printf 'int add_numbers(int a, int b) {\n  int sum = a + b;\n  return sum;\n}\nstatic int quiet(int x) {\n  return x * 2;\n}\nint counted = 4;\nint main(void) { return add_numbers(1, quiet(2)) - 5; }\n' > dbg.c
clang -g -O0 -c dbg.c && clang "${nfld[@]}" -o dbg dbg.o && ./dbg && dsymutil dbg -o dbg.dSYM 2> err; says "dsymutil's warnings" "" cat err
says "functions in the debug information" "add_numbers main quiet" sh -c "dwarfdump --debug-info dbg.dSYM | awk '/TAG_subprogram/ { f = 1 } f && /AT_name/ { gsub(/[(\")]/, \"\", \$2); print \$2; f = 0 }' | sort | tr '\n' ' ' | sed 's/ \$//'"
says "a line" "quiet (in dbg) (dbg.c:6)" sh -c 'atos -o dbg.dSYM/Contents/Resources/DWARF/dbg $(nm dbg | awk "/ _quiet/ { print \"0x\" \$1 }" | xargs -I{} printf "0x%x" $(( $(nm dbg | awk "/ _quiet/ { print \"0x\" \$1 }") + 12 )))'

# ---- the compiler's run-time libraries: sanitizers, coverage, profiles
cat > san.c <<'END'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc, char **argv) { char *p = malloc(8); strcpy(p, "fine"); if (argc > 1) p[8] = 1; puts(p); free(p); return 0; }
END
for flags in -fsanitize=address,undefined -fsanitize=thread --coverage "-fprofile-instr-generate -fcoverage-mapping"; do
  clang -g "${nfld[@]}" $flags san.c -o san && says "$flags" "fine" ./san
done
says "a profile" "1" sh -c 'xcrun llvm-profdata merge default.profraw -o p.profdata && xcrun llvm-cov report ./san -instr-profile=p.profdata | grep -c "^san.c\|/san.c"'
says "coverage" "1" sh -c 'ls *san.gcda | wc -l | tr -d " "'
clang -g "${nfld[@]}" -fsanitize=address san.c -o san; says "what the sanitizer finds" "1" sh -c './san x 2>&1 | grep -c "#0 .* in main san.c:4"'
clang "${nfld[@]}" -Wl,-sectalign,__TEXT,__const,0x1000 -Wl,-sectalign,__DATA,__mine,800 -o e part.o part2.o -Wl,-alias,_original,_alias_name -Wl,-U,_maybe
./e > /dev/null && says "-sectalign" "2^11 (2048)" sh -c 'otool -l e | awk "/sectname __mine/ { p = 1 } p && / align / { print \$2, \$3; p = 0 }"' || bad "-sectalign: the program"

# ---- the native build
for f in lib main other; do $cxx -g -O1 -c $f.cpp -o $f.o; done
same_bytes main.o other.o lib.o; same_bytes -Wl,-dead_strip main.o other.o -L. -larch; same_bytes -shared lib.o; same_bytes -fobjc-arc objc.o -framework Foundation

# ---- what is an error
echo 'extern int missing(void); int main(void) { return missing(); }' > u.c; echo 'int twice = 1; int main(void) { return 0; }' > t1.c; echo 'int twice = 2;' > t2.c
clang -c u.c t1.c t2.c; head -c 300 t1.o > cut.o; echo text > plain.o; clang -arch x86_64 -c t2.c -o x86.o 2> /dev/null; clang -flto -c t2.c -o lto.o
refuses "undefined symbol _missing, used in u.o" u.o -lSystem
refuses "duplicate symbol _twice: t1.o and t2.o" t1.o t2.o -lSystem
refuses "undefined symbol _main: the program has no entry" t2.o -lSystem
refuses "cannot find -lnosuch" t1.o -lnosuch
refuses "cannot find -framework Nosuch" t1.o -framework Nosuch
refuses "cannot open none.o" none.o
refuses "plain.o: not a Mach-O file" plain.o
refuses "cut.o:" cut.o
leaves "x86.o: not a file for arm64" t1.o x86.o
leaves "lto.o: LLVM bitcode" t1.o lto.o
leaves "option -r: not supported for macOS" -r t1.o
leaves "option -frobnicate: not supported" -frobnicate t1.o
leaves "-arch x86_64: only arm64" -arch x86_64 t1.o
clang "${nfld[@]}" -B "$repo/scripts/nfld-or-ld" -o e t1.o -flto 2> /dev/null; NFLD_FALLBACK_LOG=$work/log clang -B "$repo/scripts/nfld-or-ld" -o e t1.o -Wl,-no_fixup_chains && ./e && says "what nfld leaves, Apple's ld links" "nfld: option -no_fixup_chains: not supported for macOS" cat log

echo "nfld for macOS: $pass passed, $fail failed"
[ "$fail" = 0 ]
