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
  .section .rodata
  .p2align 3
table:
  .dword 2b
  .dword 3b
size:
  .dword 3b - asm_sum
END
# (`call 1f` leaves ra inside: the ld of it at the end puts the caller's back)
for flags in "-O0 -g" "-O2" "-Os -ffunction-sections -fdata-sections -Wl,--gc-sections" "-O2 -g -mno-relax" \
             "-O1 -march=rv64g -mabi=lp64d" "-O2 -mcmodel=medany -Wl,--build-id"; do
  # shellcheck disable=SC2086
  same_riscv "$flags" g++ $flags main.cpp other.cpp align.s -pthread
done
echo '#include <stdio.h>
int main(void) { puts("c"); return 0; }' > c.c
same_riscv "C" gcc -O2 c.c

# what it does not take is left to another linker
$cross-gcc -c c.c -o c.o
leaves "only static executables" -shared c.o
leaves "only static executables" -pie c.o
gcc -c -o x86.o probe.c
refuses "an object for another machine" c.o x86.o
echo "nfld riscv: $pass passed, $fail failed"
[ "$fail" = 0 ]
