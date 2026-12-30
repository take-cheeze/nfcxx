#!/usr/bin/env bash
# nfld's riscv64 (scripts/nfld-riscv.rb, docs/notes/nfld.md, "RISC-V"): static programs linked by it and by the cross GNU ld do
# the same under qemu.   bash tests/nfld/riscv.sh (run.sh runs it)
# NFLD_REQUIRE_RISCV=1: a missing cross compiler or qemu is a failure.
set -u
here=$(cd "$(dirname "$0")" && pwd -P); repo=$(cd "$here/../.." && pwd -P)
cross=riscv64-linux-gnu
if ! command -v $cross-g++ > /dev/null || ! command -v qemu-riscv64 > /dev/null; then
  [ -z "${NFLD_REQUIRE_RISCV:-}" ] || { echo "FAIL riscv: no $cross-g++ or qemu-riscv64"; exit 1; }
  echo "nfld riscv: skipped (no $cross-g++ or qemu-riscv64)"; exit 0
fi
[ "$(uname -sm)" = "Linux x86_64" ] || { echo "nfld riscv: skipped (Linux x86-64 only)"; exit 0; }
. "$here/lib.sh"

# same_riscv NAME DRIVER ARGS...: a static program linked twice, run twice
same_riscv() {
  local name="riscv $1" driver=$cross-$2; shift 2
  "$driver" -static -o ref "$@" || { bad "$name: GNU ld"; return; }
  "$driver" "${nfld[@]}" -static -o new "$@" || { bad "$name: nfld"; return; }
  timeout 60 qemu-riscv64 ./ref > ref.out 2>&1; local want=$?
  timeout 60 qemu-riscv64 ./new > new.out 2>&1; local got=$?
  if [ "$want" = "$got" ] && cmp -s ref.out new.out; then ok; else bad "$name: exit $got, expected $want"; diff ref.out new.out | head -5; fi
  says "$name: readelf's warnings" "" sh -c "$cross-readelf -aW --debug-dump=info,line,frames new 2>&1 > /dev/null"
  if [ -n "$native" ]; then
    NFCXX_NFLD_BACKEND=mrbbc "$driver" "${nfld[@]}" -static -o native "$@"
    if cmp -s new native; then ok; else bad "$name: the native build writes other bytes"; fi
  fi
}

cat > main.cpp <<'END'
#include <cmath>
#include <iostream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
thread_local int tl = 5;
thread_local int tz;
extern thread_local int shared_tls;
int weak_thing() __attribute__((weak));
extern "C" int asm_sum(void);
static int three(int x) { return x * 3; }
extern "C" { static int (*pick(void))(int) { return three; } int chosen(int) __attribute__((ifunc("pick"))); }
struct Loud { const char *s; ~Loud() { std::cout << "bye " << s << "\n"; } };
static void boom(int n) { Loud l{"boom"}; if (n > 2) throw std::runtime_error("deep " + std::to_string(n)); boom(n + 1); }
int main(int argc, char **) {
  std::map<std::string, int> m{{"b", 2}, {"a", 1}};
  std::mutex mu; std::vector<std::thread> ts; int sum = 0;
  for (int i = 0; i < 4; i++) ts.emplace_back([&, i] { tl += i; tz += 1; shared_tls += i; std::lock_guard<std::mutex> g(mu); sum += tl + tz + shared_tls; });
  for (auto &t : ts) t.join();
  try { boom(argc); } catch (const std::exception &e) { std::cout << "caught " << e.what() << "\n"; }
  for (auto &[k, v] : m) std::cout << k << v << " ";
  std::cout << "\n" << sum << " " << std::sqrt(2.0 * argc) << " " << chosen(argc) << " " << asm_sum() << " " << (weak_thing ? 1 : 0) << std::endl;
}
END
echo 'thread_local int shared_tls = 100;' > other.cpp
# Alignments behind one another, each of which loses bytes, and what names places behind them: labels, a symbol's size, a table
cat > align.s <<'END'
  .text
  .globl asm_sum
  .type asm_sum, @function
asm_sum:
  addi sp, sp, -16
  sd ra, 8(sp)
  li a0, 0
  call 1f
  .p2align 4
1:
  .p2align 5
  la t0, table
  ld t1, 0(t0)
  .p2align 3
  ld t2, 8(t0)
  sub t2, t2, t1
  la t3, asm_sum
  sub t1, t1, t3
  add a0, t1, t2
  li t4, 0
  beq a0, t4, 3f
  .p2align 6
2:
  la t5, size
  ld t5, 0(t5)
  add a0, a0, t5
3:
  ld ra, 8(sp)
  addi sp, sp, 16
  ret
  .size asm_sum, .-asm_sum
  .section .data.rel.ro, "aw"
  .p2align 3
table:
  .dword 2b
  .dword 3b
size:
  .dword 3b - asm_sum
END
# (`call 1f` leaves ra inside: the ld of it at the end puts the caller's back)
for flags in "-O0 -g" "-O2" "-Os -ffunction-sections -fdata-sections -Wl,--gc-sections" "-O2 -g -mno-relax" \
             "-O1 -march=rv64g -mabi=lp64d" "-O2 -mcmodel=medany -Wl,--build-id" "-O2 -g -Wl,--no-relax"; do
  # shellcheck disable=SC2086
  same_riscv "$flags" g++ $flags main.cpp other.cpp align.s -pthread
done
printf '#include <stdio.h>\nint main(void) { puts("c"); return 0; }\n' > c.c
same_riscv "C" gcc -O2 c.c

# dynamic programs: PIE and not, static PIE, and a shared library with its program, each linked by either linker
run() { timeout 60 qemu-riscv64 -L /usr/$cross "$@"; }
dynamic() { # NAME DRIVER MODE ARGS...
  local name="riscv $1 $3" driver=$cross-$2 mode=$3; shift 3
  # shellcheck disable=SC2086
  "$driver" $mode -o ref "$@" || { bad "$name: GNU ld"; return; }
  # shellcheck disable=SC2086
  "$driver" $mode "${nfld[@]}" -o new "$@" || { bad "$name: nfld"; return; }
  run ./ref > ref.out 2>&1; local want=$?
  run ./new > new.out 2>&1; local got=$?
  if [ "$want" = "$got" ] && cmp -s ref.out new.out; then ok; else bad "$name: exit $got, expected $want"; diff ref.out new.out | head -5; fi
  says "$name: readelf's warnings" "" sh -c "$cross-readelf -aW new 2>&1 > /dev/null"
  if [ -n "$native" ]; then
    # shellcheck disable=SC2086
    NFCXX_NFLD_BACKEND=mrbbc "$driver" $mode "${nfld[@]}" -o native "$@"
    if cmp -s new native; then ok; else bad "$name: the native build writes other bytes"; fi
    # (the native build relaxes each object on a thread where it has them: scripts/parallel_map.rb; the same by processes)
    # shellcheck disable=SC2086
    PARALLEL_MAP_FORK=1 NFCXX_NFLD_BACKEND=mrbbc "$driver" $mode "${nfld[@]}" -o forked "$@"
    if cmp -s native forked; then ok; else bad "$name: threads and processes write other bytes"; fi
  fi
}
for flags in "-O0 -g" "-O2 -fPIE"; do
  # shellcheck disable=SC2086
  for mode in -pie -no-pie -rdynamic; do # (no -static-pie: Ubuntu's cross C library has no rcrt1.o)
    dynamic "$flags" g++ "$mode" $flags -fPIE main.cpp other.cpp align.s -pthread
  done
done
cat > lib.cpp <<'END'
#include <stdexcept>
__thread int in_lib = 7;
static __thread int mine = 3;
int counter = 40;
int hook() { return 1; }
int use(int x) { mine += x; in_lib += 1; return hook() + mine + in_lib + counter; }
void fail() { throw std::runtime_error("from the library"); }
END
cat > app.cpp <<'END'
#include <cstdio>
#include <dlfcn.h>
#include <stdexcept>
extern __thread int in_lib;
extern int counter;
int use(int);
void fail();
int hook() { return 100; }
int missing() __attribute__((weak));
int (*volatile taken)(int) = use;
int main() {
  counter += 2;
  printf("%d %d %d %d %d\n", use(1), taken(2), in_lib, counter, missing ? 1 : 0);
  try { fail(); } catch (const std::exception &e) { puts(e.what()); }
}
END
mkdir -p by-sys by-new
for opt in -O0 -O2; do
  $cross-g++ $opt -fPIC -shared -Wl,-soname,libr.so -o by-sys/libr.so lib.cpp || bad "riscv: GNU ld: libr.so"
  $cross-g++ $opt -fPIC -shared -Wl,-soname,libr.so "${nfld[@]}" -o by-new/libr.so lib.cpp || bad "riscv: nfld: libr.so"
  for how in "-fPIE -pie" "-fno-pie -no-pie"; do
    # shellcheck disable=SC2086
    $cross-g++ $opt $how -o ref app.cpp -Lby-sys -lr -Wl,-rpath,'$ORIGIN/by-sys' && run ./ref > ref.out 2>&1 || bad "riscv $opt $how: the reference"
    for lib in sys new; do
      for linker in sys new; do
        [ $lib$linker = syssys ] && continue
        with=(); [ $linker = new ] && with=("${nfld[@]}")
        rm -f prog
        # shellcheck disable=SC2086
        $cross-g++ $opt $how ${with[@]+"${with[@]}"} -o prog app.cpp -Lby-$lib -lr -Wl,-rpath,'$ORIGIN/by-'$lib && run ./prog > new.out 2>&1
        rc=$?
        if [ $rc = 0 ] && cmp -s ref.out new.out; then ok; else bad "riscv $opt $how: library by $lib, program by $linker: exit $rc"; diff ref.out new.out | head -5; fi
      done
    done
  done
done

# -r: one object of several, which either linker then links; --emit-relocs; -N
printf 'int helper(int);\nint big(int x) { return helper(x) + 1; }\n' > r1.c
printf '#include <stdio.h>\nint big(int);\n__thread int t = 2;\nint helper(int x) { return x * t; }\nint main(void) { printf("%%d\\n", big(3)); return 0; }\n' > r2.c
for opt in -O0 -O2; do
  $cross-gcc $opt -g -ffunction-sections -c r1.c r2.c || bad "riscv: -r: compile"
  $cross-gcc "${nfld[@]}" -nostdlib -static -r r1.o r2.o -o rr.o || bad "riscv $opt: -r"
  same_riscv "of a -r object $opt" gcc rr.o
  same_riscv "--emit-relocs $opt" gcc r1.o r2.o -Wl,-q
done
$cross-gcc "${nfld[@]}" -static -o q r1.o r2.o -Wl,-q && $cross-readelf -rW q > rels && grep -q "R_RISCV_PCREL_LO12_I .* \.L" rels && ok ||
  bad "riscv: --emit-relocs: %pcrel_lo names its auipc's label"
printf 'static int d = 3;\nvoid _start(void) { register long a7 __asm__("a7") = 93; register long a0 __asm__("a0") = d - 3;\n  __asm__ volatile("ecall" :: "r"(a7), "r"(a0)); for (;;); }\n' > fs.c
$cross-gcc -O1 -ffreestanding -c fs.c
for how in -n -N; do
  $cross-gcc "${nfld[@]}" -nostdlib -static fs.o -o fs -Wl,$how && qemu-riscv64 ./fs && ok || bad "riscv: $how"
done

# TLS descriptors, which clang writes (gcc 13 does not): local exec in a program, initial exec for a library's variable
tlsdesc="clang --target=$cross -mtls-dialect=desc -fPIC"
printf '__thread int t; int f(void) { return t; }\n' > probe_tls.c
if command -v clang > /dev/null && $tlsdesc -c probe_tls.c -o probe_tls.o 2> /dev/null; then
  printf '#include <stdio.h>\n__thread int here = 7;\n__thread char wide[5000];\nstatic __thread long mine = 100;\nextern __thread int there;\nint bump(void);\nint main(void) { wide[4999] = 3; there += 1; mine += here; printf("%%d %%ld %%d %%d %%d\\n", here, mine, wide[4999], there, bump()); return 0; }\n' > ta.c
  printf '__thread int there = 40;\nint bump(void) { return ++there; }\n' > tb.c
  $cross-gcc -O2 -fPIC -c tb.c -o tbg.o && $cross-gcc -shared tbg.o -o libtb.so
  echo "7 107 3 41 42" > want
  for opt in -O0 -O2; do
    $tlsdesc $opt -c ta.c -o ta.o && $tlsdesc $opt -c tb.c -o tb.o || bad "riscv: TLS descriptors: compile"
    $cross-gcc "${nfld[@]}" -static ta.o tb.o -o s && qemu-riscv64 ./s > got && cmp -s want got && ok || bad "riscv $opt: TLS descriptors, local exec"
    $cross-gcc "${nfld[@]}" ta.o libtb.so -o d -Wl,-rpath,'$ORIGIN' && run ./d > got && cmp -s want got && ok ||
      bad "riscv $opt: TLS descriptors, initial exec"
  done
  leaves "TLS descriptors in a shared library are not supported" -shared tb.o
fi

# what it does not take is left to another linker
$cross-gcc -c c.c -o c.o
echo 'int near = 1; int get(void) { return near; }' > np.c; $cross-gcc -O2 -fno-pic -c np.c
refuses "needs an object compiled with -fPIC" -shared np.o
gcc -c -o x86.o probe.c
refuses "an object for another machine" c.o x86.o
# a call that reaches its target is one jal; a far one stays two instructions
printf 'int f(int);\nint main(void) { return f(1) - 2; }\n' > near.c; printf 'int f(int x) { return x + 1; }\n' > f.c
$cross-gcc -O2 -static "${nfld[@]}" -o relaxed near.c f.c && $cross-gcc -O2 -static "${nfld[@]}" -Wl,--no-relax -o long near.c f.c || bad "riscv: relax: link"
says "relaxed calls" "jal" sh -c "$cross-objdump -d relaxed | sed -n '/<main>:/,/^$/p' | grep -o 'jalr\?\b' | sort -u"
says "--no-relax" "jalr" sh -c "$cross-objdump -d long | sed -n '/<main>:/,/^$/p' | grep -o 'jalr\?\b' | sort -u"
printf '.text\n.globl _start\n_start: call far\n li a7, 93\n ecall\n.zero 0x200000\nfar: li a0, 7\n ret\n' > far.s
$cross-gcc -nostdlib -static "${nfld[@]}" -o far far.s && { qemu-riscv64 ./far; [ $? = 7 ]; } && ok || bad "riscv: a far call"
# rv32: static programs, with a C library's part of our own (there is no rv32 Linux one in the cross toolchain)
cat > start32.c <<'END'
// a C library's part, for Linux on rv32: _start, thread-local storage, constructors, write and exit
extern int main(void);
extern void (*__init_array_start[])(void), (*__init_array_end[])(void);
extern char __tdata_start[] __attribute__((weak));
static long call(long n, long a, long b, long c) {
  register long a7 __asm__("a7") = n, a0 __asm__("a0") = a, a1 __asm__("a1") = b, a2 __asm__("a2") = c;
  __asm__ volatile("ecall" : "+r"(a0) : "r"(a7), "r"(a1), "r"(a2) : "memory");
  return a0;
}
void print(int v) { char b[16]; int n = 15; unsigned u = v; b[n] = '\n'; do b[--n] = '0' + u % 10; while ((u /= 10) != 0); call(64, 1, (long)(b + n), 16 - n); }
struct phdr { unsigned type, offset, vaddr, paddr, filesz, memsz, flags, align; };
void __tls(unsigned long *stack) {
  unsigned long *p = stack + 1 + stack[0] + 1;
  while (*p++) ;
  struct phdr *ph = 0; unsigned n = 0;
  for (; p[0]; p += 2) { if (p[0] == 3) ph = (void *)p[1]; if (p[0] == 5) n = p[1]; }
  static char block[1 << 16] __attribute__((aligned(64)));
  for (unsigned i = 0; i < n; i++)
    if (ph[i].type == 7) for (unsigned k = 0; k < ph[i].filesz; k++) block[k] = ((char *)ph[i].vaddr)[k];
  __asm__ volatile("mv tp, %0" :: "r"(block));
}
void __go(unsigned long *stack) {
  __tls(stack);
  for (void (**f)(void) = __init_array_start; f < __init_array_end; f++) (*f)();
  call(93, main(), 0, 0);
}
__asm__(".globl _start\n_start:\n .option push\n .option norelax\n la gp, __global_pointer$\n .option pop\n mv a0, sp\n call __go\n");
void *memcpy(void *d, const void *s, unsigned long n) { char *x = d; const char *y = s; while (n--) *x++ = *y++; return d; }
void *memset(void *d, int c, unsigned long n) { char *x = d; while (n--) *x++ = c; return d; }
END
cat > main32.cpp <<'END'
extern "C" void print(int);
thread_local int tl = 5; thread_local char wide[5000]; extern thread_local int other_tl;
template <class T> struct Sum { static int count; static T of(const T *p, int n) { T t{}; while (n--) t += *p++; count++; return t; } };
template <class T> int Sum<T>::count;
struct Shape { virtual int sides() const = 0; };
struct Tri : Shape { int sides() const override { return 3; } };
struct Quad : Shape { int sides() const override { return 4; } };
Tri tri; Quad quad; Shape *shapes[] = {&tri, &quad};
struct Early { int v; Early() : v(41) { v++; } } early;
int weak_thing() __attribute__((weak));
int helper(int);
int table_of(int);
const char *words[] = {"alpha", "beta", "gamma"};
extern "C" int main() {
  int a[] = {1, 2, 3, 4};
  print(Sum<int>::of(a, 4)); print(helper(2)); print(Sum<int>::count);
  for (auto s : shapes) print(s->sides());
  print(early.v); tl += 2; wide[4999] = 9; print(tl + wide[4999] + other_tl);
  print(weak_thing ? 1 : 0); print(words[helper(0) % 3][0]);
  for (int i = 0; i < 8; i++) print(table_of(i));
  return 0;
}
END
cat > other32.cpp <<'END'
thread_local int other_tl = 100;
template <class T> struct Sum { static int count; static T of(const T *p, int n) { T t{}; while (n--) t += *p++; count++; return t; } };
template <class T> int Sum<T>::count;
int helper(int x) { int a[] = {x, x, x}; return Sum<int>::of(a, 3); }
int table_of(int i) { switch (i) { case 0: return 7; case 1: return 11; case 2: return 13; case 3: return 17; case 4: return 19; case 5: return 23; default: return 1; } }
END
rv32="-ffreestanding -fno-pic -nostdlib -static"
cxx32="-fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit"
for flags in "-march=rv32gc -mabi=ilp32d -O0 -g" "-march=rv32gc -mabi=ilp32d -O2 -ffunction-sections -Wl,--gc-sections" \
             "-march=rv32imac -mabi=ilp32 -Os -mcmodel=medany -Wl,--build-id" "-march=rv32gc -mabi=ilp32d -O2 -g -mno-relax"; do
  name="rv32 $flags"
  # shellcheck disable=SC2086
  $cross-gcc $flags $rv32 -c start32.c && $cross-g++ $flags $rv32 $cxx32 -c main32.cpp other32.cpp &&
    $cross-gcc $flags $rv32 start32.o main32.o other32.o -o ref || { bad "$name: GNU ld"; continue; }
  # shellcheck disable=SC2086
  $cross-gcc $flags $rv32 "${nfld[@]}" start32.o main32.o other32.o -o new || { bad "$name: nfld"; continue; }
  timeout 60 qemu-riscv32 ./ref > ref.out; want=$?
  timeout 60 qemu-riscv32 ./new > new.out; got=$?
  if [ "$want" = "$got" ] && [ -s ref.out ] && cmp -s ref.out new.out; then ok; else bad "$name: exit $got, expected $want"; diff ref.out new.out | head -5; fi
  says "$name: readelf's warnings" "" sh -c "$cross-readelf -aW new 2>&1 > /dev/null"
  says "$name: ELF32" "ELF32" sh -c "$cross-readelf -h new | grep -o ELF32"
  if [ -n "$native" ]; then
    # shellcheck disable=SC2086
    NFCXX_NFLD_BACKEND=mrbbc $cross-gcc $flags $rv32 "${nfld[@]}" start32.o main32.o other32.o -o native
    if cmp -s new native; then ok; else bad "$name: the native build writes other bytes"; fi
  fi
done
flags="-march=rv32gc -mabi=ilp32d"
# shellcheck disable=SC2086
$cross-gcc $flags $rv32 "${nfld[@]}" start32.o main32.o other32.o -o high -Wl,--image-base=0x80000000 && qemu-riscv32 ./high > high.out &&
  cmp -s ref.out high.out && ok || bad "rv32: a program above 2 GiB"
echo '__thread int t; int *at(void) { return &t; } void *__tls_get_addr(void *p) { return p; } void _start(void) {}' > gd.c
# shellcheck disable=SC2086
$cross-gcc $flags -O2 -fPIC -c gd.c -o gd32.o
leaves "rv32: general-dynamic TLS" -m elf32lriscv -static gd32.o
# shellcheck disable=SC2086
$cross-gcc $flags -O2 -fno-pic -c other32.cpp -o o32.o
leaves "rv32: -r: not supported" -r o32.o
leaves "rv32: shared libraries and position-independent programs: not supported" -shared o32.o
refuses "an object of 64 bits, unlike" o32.o c.o

# linker scripts (-T): GNU ld's own, then one with sections at places of their own, a PROVIDE that only another uses and a
# comment that is not ASCII (as picolibc's has)
default_script() { $cross-ld "$@" --verbose | sed -n '/^=====/,/^=====/p' | sed '1d;$d'; }
default_script > def64.ld
default_script -melf32lriscv > def32.ld
same_riscv "-T GNU ld's script" g++ -O2 main.cpp other.cpp align.s -pthread -Wl,-T,def64.ld
printf '/* \302\251 */\nSECTIONS {\n  . = 0x10000 + SIZEOF_HEADERS;\n  .text : { KEEP(*(.text.first)) *(.text .text.startup* .text.unlikely*) }\n  .far 0x400000 : { *(.text.*) }\n  .rodata 0x410000 : { *(.rodata* .srodata*) }\n  . = 0x420000;\n  .init_array : { PROVIDE(__init_array_start = .); KEEP(*(.init_array*)) PROVIDE(__init_array_end = .); }\n  .data : { *(.data*) __global_pointer$ = . + 0x800; *(.sdata*) }\n  .tdata : { PROVIDE(__data_end = .); *(.tdata*) }\n  .tbss : { *(.tbss*) }\n  .bss : { *(.sbss*) *(.bss*) *(COMMON) }\n  PROVIDE(__data_size = __data_end - __init_array_start);\n  ASSERT(__data_size >= 0, "size")\n}\n' > own.ld
for flags in "-march=rv32gc -mabi=ilp32d" "-march=rv64gc -mabi=lp64d -mcmodel=medany"; do
  # shellcheck disable=SC2086
  $cross-gcc $flags $rv32 -O2 -ffunction-sections -c start32.c && $cross-g++ $flags $rv32 $cxx32 -O2 -ffunction-sections -c main32.cpp other32.cpp ||
    { bad "riscv -T $flags: compile"; continue; }
  # (rv64's ELF has other program headers than the ones start32.c reads: only the link is tried there)
  for script in own.ld def32.ld; do
    case "$flags" in
      *rv32*)
        # shellcheck disable=SC2086
        $cross-gcc $flags $rv32 start32.o main32.o other32.o -o gnu -Wl,-T,$script && qemu-riscv32 ./gnu > gnu.out && [ -s gnu.out ] &&
          $cross-gcc $flags $rv32 "${nfld[@]}" start32.o main32.o other32.o -o scripted -Wl,-T,$script && qemu-riscv32 ./scripted > scripted.out &&
          cmp -s gnu.out scripted.out && ok || bad "rv32: -T $script" ;;
      *)
        [ $script = def32.ld ] && continue
        # shellcheck disable=SC2086
        $cross-gcc $flags $rv32 "${nfld[@]}" start32.o main32.o other32.o -o scripted -Wl,-T,$script &&
          $cross-readelf -SW scripted | grep -q ' \.far ' && ok || bad "rv64: -T $script" ;;
    esac
  done
done

# relaxation: data within gp's reach and beyond it, thread variables near tp and far from it, calls that become c.j, c.jal
# or jal. The programs have to say what GNU ld's say, with code about as small.
{
  echo 'void print(int);'
  for i in $(seq 0 199); do
    case $((i % 5)) in
      0) echo "int v$i = $i; static int use$i(int x) { v$i += x; return v$i; }" ;;
      1) echo "char v$i = 3; static int use$i(int x) { return v$i + x; }" ;;
      2) echo "static long long v$i[$((i % 7 + 1))] = {$i}; static int use$i(int x) { v$i[x % $((i % 7 + 1))] += 3; return (int)v$i[0]; }" ;;
      3) echo "__thread int v$i = $i; static int use$i(int x) { v$i += x; return v$i; }" ;;
      4) echo "__thread char v$i[$((i * 3 + 100))]; static int use$i(int x) { v$i[7] = x; return v$i[7] + v$i[x]; }" ;;
    esac
    echo "__attribute__((noinline)) int call$i(int x) { return use$i(x); }"
  done
  printf 'int main(void) { volatile int one = 1; int t = 0; '
  for i in $(seq 0 199); do printf 't += call%s(one); ' "$i"; done
  echo 'print(t); return 0; }'
} > relax.c
text_size() { $cross-size -A "$1" | awk '$1 == ".text" { print $2 }'; }
for flags in "-march=rv32gc -mabi=ilp32d -O2" "-march=rv32imac -mabi=ilp32 -Os -mcmodel=medany" "-march=rv32gc -mabi=ilp32d -O2 -msmall-data-limit=64"; do
  # shellcheck disable=SC2086
  $cross-gcc $flags $rv32 -c start32.c relax.c && $cross-gcc $flags $rv32 start32.o relax.o -o gnu &&
    $cross-gcc $flags $rv32 "${nfld[@]}" start32.o relax.o -o new && $cross-gcc $flags $rv32 "${nfld[@]}" start32.o relax.o -o nogp -Wl,--no-relax-gp ||
    { bad "rv32 relax $flags: link"; continue; }
  want=$(qemu-riscv32 ./gnu)
  says "rv32 relax $flags" "$want" qemu-riscv32 ./new
  says "rv32 relax $flags --no-relax-gp" "$want" qemu-riscv32 ./nogp
  [ "$(text_size new)" -le $(($(text_size gnu) + 64)) ] && [ "$(text_size nogp)" -gt "$(text_size new)" ] && ok ||
    bad "rv32 relax $flags: .text $(text_size new), GNU ld $(text_size gnu), --no-relax-gp $(text_size nogp)"
done
$cross-objdump -d new | grep -q 'jal.*<call' && $cross-objdump -d --no-show-raw-insn -M no-aliases new | grep -q 'c\.jal' && ok || bad "rv32: relax: c.jal"
sed 's/^void print(int);$/#include <stdio.h>\nstatic void print(int t) { printf("%d\\n", t); }/' relax.c > relax64.c
same_riscv "relax -O2" gcc -O2 relax64.c

echo "nfld riscv: $pass passed, $fail failed"
[ "$fail" = 0 ]
