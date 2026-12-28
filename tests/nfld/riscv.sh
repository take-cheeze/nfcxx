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

# what it does not take is left to another linker
$cross-gcc -c c.c -o c.o
leaves "riscv64: -r is not supported" -r c.o
echo 'int near = 1; int get(void) { return near; }' > np.c; $cross-gcc -O2 -fno-pic -c np.c
refuses "needs an object compiled with -fPIC" -shared np.o
gcc -c -o x86.o probe.c
refuses "an object for another machine" c.o x86.o
echo "SECTIONS { .text : { *(.text*) } }" > t.ld; leaves "-T: not supported for riscv64" -T t.ld c.o
# a call that reaches its target is one jal; a far one stays two instructions
printf 'int f(int);\nint main(void) { return f(1) - 2; }\n' > near.c; printf 'int f(int x) { return x + 1; }\n' > f.c
$cross-gcc -O2 -static "${nfld[@]}" -o relaxed near.c f.c && $cross-gcc -O2 -static "${nfld[@]}" -Wl,--no-relax -o long near.c f.c || bad "riscv: relax: link"
says "relaxed calls" "jal" sh -c "$cross-objdump -d relaxed | sed -n '/<main>:/,/^$/p' | grep -o 'jalr\?\b' | sort -u"
says "--no-relax" "jalr" sh -c "$cross-objdump -d long | sed -n '/<main>:/,/^$/p' | grep -o 'jalr\?\b' | sort -u"
printf '.text\n.globl _start\n_start: call far\n li a7, 93\n ecall\n.zero 0x200000\nfar: li a0, 7\n ret\n' > far.s
$cross-gcc -nostdlib -static "${nfld[@]}" -o far far.s && { qemu-riscv64 ./far; [ $? = 7 ]; } && ok || bad "riscv: a far call"
echo "nfld riscv: $pass passed, $fail failed"
[ "$fail" = 0 ]
