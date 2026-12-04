#!/usr/bin/env bash
# The fibers on 32-bit Arm (mrbrt.c, "Fiber"): the Thumb-2 switch and the heap stacks that a microcontroller such as the Wio
# Terminal's Cortex-M4F uses (no MMU, mmap or ucontext). QBE has no 32-bit Arm backend, so the runtime is driven from C:
#   - fiber_test.c, built for armhf Linux in Thumb-2 (static) and run under qemu-arm, in the word layouts 8, 4 and 16, with
#     the conservative collector, with swapcontext, and with MRBBC_GC_THRESHOLD=1; and its overflow mode, which must abort
#     with "fiber stack overflow";
#   - mrbrt.c compiled (not linked) for bare-metal Cortex-M with newlib: the M4F (hard float, s16-s31 saved), the M4 with
#     soft float, and the M0 (Thumb-1: no switch, Fiber.new raises NotImplementedError).
# Exit 77 (skip) without arm-linux-gnueabihf-gcc, qemu-arm or arm-none-eabi-gcc (Debian/Ubuntu: gcc-arm-linux-gnueabihf,
# libc6-dev-armhf-cross, qemu-user, gcc-arm-none-eabi, libnewlib-arm-none-eabi).
#
#   tests/mrbbc/runtime/fiber_arm.sh
set -u
root=$(cd "$(dirname "$0")/../../.." && pwd)
rt=$root/tests/mrbbc/runtime
for tool in arm-linux-gnueabihf-gcc qemu-arm arm-none-eabi-gcc; do
  if ! command -v "$tool" > /dev/null; then
    echo "mrbbc-fiber-arm: skipped (needs $tool)"
    exit 77
  fi
done
work=${TMPDIR:-/tmp}/mrbbc-fiber-arm.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT
arch="-mthumb -march=armv7-a+fp -mfloat-abi=hard"
warn="-std=c99 -Wall -Wextra -Werror -O2"

# Onigmo (the Regexp the runtime links), cross-built once for armhf
onig_out=$(MRBBC_ONIGMO_HOST=arm-linux-gnueabihf CFLAGS="-O2 $arch" "$rt/onigmo.sh" "$root/build/mrbbc-onigmo-armhf") || exit 1
onig_inc=$(printf '%s\n' "$onig_out" | sed -n 1p)
onig_lib=$(printf '%s\n' "$onig_out" | sed -n 2p)

fail=0
for cfg in "-DMRBBC_VALUE=8" "-DMRBBC_VALUE=4" "-DMRBBC_VALUE=16" "-DMRBBC_VALUE=8 -DMRBBC_GC_CONSERVATIVE=1" \
           "-DMRBBC_VALUE=8 -DMRBBC_FIBER_UCONTEXT=1"; do
  # shellcheck disable=SC2086
  if ! arm-linux-gnueabihf-gcc $arch -static $warn $cfg -I"$onig_inc" -o "$work/fiber_test" "$rt/fiber_test.c" \
       "$rt/mrbrt.c" "$onig_lib" -lm; then
    echo "FAIL fiber_test ($cfg): the build failed"
    fail=1
    continue
  fi
  for th in "" 1; do
    if ! got=$(MRBBC_GC_THRESHOLD=$th qemu-arm "$work/fiber_test" 2>&1); then
      echo "FAIL fiber_test ($cfg, threshold ${th:-default}): $got"
      fail=1
    fi
  done
done

# a fiber that overflows its 16 KiB stack: the canary finds it
# shellcheck disable=SC2086
arm-linux-gnueabihf-gcc $arch -static $warn -DMRBBC_VALUE=8 -DMRBBC_FIBER_STACK=16384 -DMRBBC_FIBER_TEST_STACK=16384 \
  -I"$onig_inc" -o "$work/fiber_overflow" "$rt/fiber_test.c" "$rt/mrbrt.c" "$onig_lib" -lm || fail=1
got=$(qemu-arm "$work/fiber_overflow" overflow 2>&1)
case "$got" in
  *"fiber stack overflow"*) ;;
  *) echo "FAIL fiber_test overflow: $got"; fail=1 ;;
esac

# bare-metal Cortex-M with newlib: the runtime compiles (Onigmo's headers are the target-independent ones)
for cpu in "-mcpu=cortex-m4 -mfloat-abi=hard -mfpu=fpv4-sp-d16" "-mcpu=cortex-m4 -mfloat-abi=soft" "-mcpu=cortex-m0"; do
  # shellcheck disable=SC2086
  if ! arm-none-eabi-gcc $cpu -mthumb $warn -DMRBBC_VALUE=8 -I"$onig_inc" -c -o "$work/mrbrt_m.o" "$rt/mrbrt.c"; then
    echo "FAIL mrbrt.c for $cpu: the build failed"
    fail=1
  fi
done
if arm-none-eabi-gcc -mcpu=cortex-m4 -mfloat-abi=hard -mfpu=fpv4-sp-d16 -mthumb $warn -DMRBBC_VALUE=8 -I"$onig_inc" \
     -c -o "$work/mrbrt_m4.o" "$rt/mrbrt.c" &&
   arm-none-eabi-nm "$work/mrbrt_m4.o" | grep -E ' U (mmap|munmap|mprotect|sysconf|getcontext|makecontext|swapcontext)$'; then
  echo "FAIL mrbrt.c for the Cortex-M4F needs mmap or ucontext"
  fail=1
fi

if [ "$fail" -ne 0 ]; then
  echo "mrbbc-fiber-arm: FAILED"
  exit 1
fi
echo "mrbbc-fiber-arm: fiber_test passes on Thumb-2 under qemu-arm (layouts 8, 4, 16, conservative, ucontext; threshold 1)," \
  "the overflow is found, and mrbrt.c builds for the Cortex-M4F, M4 and M0 without mmap or ucontext"
