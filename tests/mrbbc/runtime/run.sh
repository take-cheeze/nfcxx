#!/usr/bin/env bash
# The runtime's own tests (tests/mrbbc/runtime): gc_test.c checks the collector of mrbrt.c under mrbbc_run, fiber_test.c its
# fibers. The test sets its
# own thresholds, so the two runs here differ only before its body starts; MRBBC_GC_THRESHOLD=1 over the whole programs is
# what tests/mrbbc/lower/run.sh exercises. crmath_test.c checks mrbrt_crmath.c, the sin, cos, atan2, hypot and pow of the
# runtime on a target that is not hosted.
#
#   tests/mrbbc/runtime/run.sh
set -u
root=$(cd "$(dirname "$0")/../../.." && pwd)
rt=$root/tests/mrbbc/runtime
work=${TMPDIR:-/tmp}/mrbbc-runtime.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT

# Naraku (the Regexp of mrbrt.c), built as a static library by naraku.sh: its include directory and the archive
onig_out=$("$rt/naraku.sh") || exit 1
onig_inc=$(printf '%s\n' "$onig_out" | sed -n 1p)
onig_lib=$(printf '%s\n' "$onig_out" | sed -n 2p)

# The builds do not depend on each other, and each fiber_test build compiles mrbrt.c at -O2 (~12 s): they are all started
# here, at once, and each is waited for where its test runs; the output and its order are those of one build after another.
# The fiber builds: the three stack kinds, and the small stack that must overflow.
fiber_cfgs=("" -DMRBBC_FIBER_GUARD_PAGE=1 -DMRBBC_FIBER_UCONTEXT=1)
fiber_pids=()
for i in "${!fiber_cfgs[@]}"; do
  # shellcheck disable=SC2086
  cc -std=c99 -Wall -Wextra -Werror -O2 -DMRBBC_VALUE="${MRBBC_VALUE:-8}" ${fiber_cfgs[$i]} -I"$onig_inc" \
    -o "$work/fiber_test_$i" "$rt/fiber_test.c" "$rt/mrbrt.c" "$onig_lib" -lm &
  fiber_pids+=($!)
done
cc -std=c99 -Wall -Wextra -Werror -O2 -DMRBBC_VALUE="${MRBBC_VALUE:-8}" -DMRBBC_FIBER_STACK=16384 \
  -DMRBBC_FIBER_TEST_STACK=16384 -I"$onig_inc" -o "$work/fiber_overflow" "$rt/fiber_test.c" "$rt/mrbrt.c" "$onig_lib" -lm &
overflow_pid=$!
# The native mrbgem methods (mruby_compat, run_native_gem.sh with a work directory of its own): without and with GC stress,
# under the conservative scan and freeing by count (MRBBC_RC, the natives' arena)
native_stress=("" 1)
native_gc=(-DMRBBC_GC_CONSERVATIVE=1 -DMRBBC_GC_CONSERVATIVE=1)
if [ "${MRBBC_VALUE:-8}" != 16 ]; then  # (counting needs a word layout)
  native_stress+=("" 1 "" 1)
  native_gc+=(-DMRBBC_RC=1 -DMRBBC_RC=1 "-DMRBBC_RC=1 -DMRBBC_RC_DEFERRED=1" "-DMRBBC_RC=1 -DMRBBC_RC_DEFERRED=1")
fi
native_pids=()
for i in "${!native_stress[@]}"; do
  MRBBC_VALUE="${MRBBC_VALUE:-8}" NATIVE_GC_STRESS=${native_stress[$i]} NATIVE_GC_FLAGS=${native_gc[$i]} \
    "$rt/mruby_compat/test/run_native_gem.sh" > "$work/native_$i.txt" 2>&1 &
  native_pids+=($!)
done
cc -std=c99 -Wall -Wextra -Werror -O2 -o "$work/crmath_test" "$rt/crmath_test.c" -lm &
crmath_pid=$!
# gc_test with the conservative collector (the stack scan, as a microcontroller build has it)
cc -std=c99 -Wall -Wextra -Werror -O2 -DMRBBC_VALUE="${MRBBC_VALUE:-8}" -DMRBBC_GC_CONSERVATIVE=1 -I"$onig_inc" \
  -o "$work/gc_test_cons" "$rt/gc_test.c" "$rt/mrbrt.c" "$onig_lib" -lm &
cons_pid=$!
# and with the Wio's pool: 8-byte cells, 1 KiB chunks, cells up to 256 bytes
cc -std=c99 -Wall -Wextra -Werror -O2 -DMRBBC_VALUE="${MRBBC_VALUE:-8}" -DMRBBC_GC_CONSERVATIVE=1 -DMRBBC_POOL_GRAN=8 \
  -DMRBBC_POOL_CHUNK=1024 -DMRBBC_POOL_SMALL=256 -I"$onig_inc" \
  -o "$work/gc_test_cons8" "$rt/gc_test.c" "$rt/mrbrt.c" "$onig_lib" -lm &
cons8_pid=$!
# and that pool with the 4-byte object header (MRBBC_NARROW_HDR; the 4-byte value layout on a 64-bit host has no such pool)
narrow_pid=
if [ "${MRBBC_VALUE:-8}" != 4 ]; then
  cc -std=c99 -Wall -Wextra -Werror -O2 -DMRBBC_VALUE="${MRBBC_VALUE:-8}" -DMRBBC_GC_CONSERVATIVE=1 -DMRBBC_POOL_GRAN=8 \
    -DMRBBC_POOL_CHUNK=1024 -DMRBBC_POOL_SMALL=256 -DMRBBC_NARROW_HDR=1 -I"$onig_inc" \
    -o "$work/gc_test_narrow" "$rt/gc_test.c" "$rt/mrbrt.c" "$onig_lib" -lm &
  narrow_pid=$!
fi
# and the walking pool with every chunk cut from a block of a huge page's size (POOL_BLOCKS), which a program gets to at 4 MiB
cc -std=c99 -Wall -Wextra -Werror -O2 -DMRBBC_VALUE="${MRBBC_VALUE:-8}" -DMRBBC_POOL_BLOCKS_AFTER=0 -I"$onig_inc" \
  -o "$work/gc_test_blocks" "$rt/gc_test.c" "$rt/mrbrt.c" "$onig_lib" -lm &
blocks_pid=$!
# gc_test with the symbol table of a small heap (MRBBC_SMALL_SYMBOLS, a microcontroller build's)
cc -std=c99 -Wall -Wextra -Werror -O2 -DMRBBC_VALUE="${MRBBC_VALUE:-8}" -DMRBBC_SMALL_SYMBOLS=1 -I"$onig_inc" \
  -o "$work/gc_test_small" "$rt/gc_test.c" "$rt/mrbrt.c" "$onig_lib" -lm &
small_pid=$!
cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE="${MRBBC_VALUE:-8}" -I"$onig_inc" -c -o "$work/mrbrt.o" "$rt/mrbrt.c" || exit 1
cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE="${MRBBC_VALUE:-8}" -o "$work/gc_test" "$rt/gc_test.c" "$work/mrbrt.o" "$onig_lib" -lm || exit 1
cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE="${MRBBC_VALUE:-8}" -o "$work/weak_test" "$rt/weak_test.c" "$work/mrbrt.o" "$onig_lib" -lm || exit 1
# borrowed Strings (str_borrow_test.c): mrbbc_str_new_static's bytes in place, borrowed slices, a copy before a change, the walk of the live borrows
cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE="${MRBBC_VALUE:-8}" -o "$work/str_borrow_test" "$rt/str_borrow_test.c" "$work/mrbrt.o" "$onig_lib" -lm || exit 1
# String views (str_view_test.c): a long slice shares the parent's bytes; a write on either side copies first
cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE="${MRBBC_VALUE:-8}" -o "$work/str_view_test" "$rt/str_view_test.c" "$work/mrbrt.o" "$onig_lib" -lm || exit 1
# the reference-count verifier (rc_test.c): a runtime built with MRBBC_RC_VERIFY=1 checks the counts of Hash and object
# values against the heap edges of each collection; it covers the walking pool with value size 8 only
if [ "${MRBBC_VALUE:-8}" = 8 ]; then
  cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -DMRBBC_RC_VERIFY=1 -I"$onig_inc" -c -o "$work/mrbrt_rc.o" "$rt/mrbrt.c" || exit 1
  cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -DMRBBC_RC_VERIFY=1 -o "$work/rc_test" "$rt/rc_test.c" "$work/mrbrt_rc.o" "$onig_lib" -lm || exit 1
  # its negative control (rc_neg_test.c): one dropped count, which the verifier must report
  cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -DMRBBC_RC_VERIFY=1 -o "$work/rc_neg_test" "$rt/rc_neg_test.c" "$work/mrbrt_rc.o" "$onig_lib" -lm || exit 1
  # the same with counts freeing the unreachable objects before the sweep (MRBBC_RC_FREE): the trace still decides
  cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -DMRBBC_RC_VERIFY=1 -DMRBBC_RC_FREE=1 -I"$onig_inc" -c -o "$work/mrbrt_free.o" "$rt/mrbrt.c" || exit 1
  cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -DMRBBC_RC_VERIFY=1 -DMRBBC_RC_FREE=1 -o "$work/rc_test_free" "$rt/rc_test.c" "$work/mrbrt_free.o" "$onig_lib" -lm || exit 1
  # freeing by count alone (rc_only_test.c, MRBBC_RC=1: no tracing collector), and its test under the backup trace with
  # the check that the counts free nothing the trace reaches (MRBBC_RC_CHECK)
  cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -DMRBBC_RC=1 -I"$onig_inc" -o "$work/rc_only_test" "$rt/rc_only_test.c" "$rt/mrbrt.c" "$onig_lib" -lm || exit 1
  cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -DMRBBC_RC=1 -DMRBBC_RC_TRACE_BACKUP=1 -DMRBBC_RC_CHECK=1 -I"$onig_inc" \
    -o "$work/rc_only_test_backup" "$rt/rc_only_test.c" "$rt/mrbrt.c" "$onig_lib" -lm || exit 1
  # the same with uncounted frames (MRBBC_RC_DEFERRED), alone and under the backup check
  cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -DMRBBC_RC=1 -DMRBBC_RC_DEFERRED=1 -I"$onig_inc" -o "$work/rc_deferred_test" \
    "$rt/rc_only_test.c" "$rt/mrbrt.c" "$onig_lib" -lm || exit 1
  cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -DMRBBC_RC=1 -DMRBBC_RC_DEFERRED=1 -DMRBBC_RC_TRACE_BACKUP=1 \
    -DMRBBC_RC_CHECK=1 -I"$onig_inc" -o "$work/rc_deferred_test_backup" "$rt/rc_only_test.c" "$rt/mrbrt.c" "$onig_lib" -lm || exit 1
  # cycle collection (cycle_free_test.c, MRBBC_RC_COLLECT=1): cycles and saturated counts, also under GC stress
  cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -DMRBBC_RC=1 -DMRBBC_RC_DEFERRED=1 -DMRBBC_RC_COLLECT=1 -I"$onig_inc" \
    -o "$work/cycle_free_test" "$rt/cycle_free_test.c" "$rt/mrbrt.c" "$onig_lib" -lm || exit 1
  cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -DMRBBC_RC=1 -DMRBBC_RC_DEFERRED=1 -DMRBBC_RC_COLLECT=1 -I"$onig_inc" \
    -o "$work/rc_collect_test" "$rt/rc_only_test.c" "$rt/mrbrt.c" "$onig_lib" -lm || exit 1
  # the 4-byte header and 8-byte cells under precise roots (the pool's live bits)
  for t in cycle_free_test rc_only_test; do
    cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -DMRBBC_RC=1 -DMRBBC_RC_DEFERRED=1 -DMRBBC_RC_COLLECT=1 -DMRBBC_NARROW_HDR=1 \
      -DMRBBC_POOL_GRAN=8 -DMRBBC_POOL_CHUNK=1024 -DMRBBC_POOL_SMALL=256 -I"$onig_inc" -o "$work/${t}_narrow" "$rt/$t.c" "$rt/mrbrt.c" \
      "$onig_lib" -lm || exit 1
  done
  # the pool gives empty chunks back under precise roots, tracing and counting (pool_return_test.c)
  for flags in "" "-DMRBBC_RC=1 -DMRBBC_RC_DEFERRED=1 -DMRBBC_RC_COLLECT=1 -DMRBBC_RC_DRAIN=4096"; do
    # shellcheck disable=SC2086
    cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 $flags -DMRBBC_NARROW_HDR=1 -DMRBBC_POOL_GRAN=8 -DMRBBC_POOL_CHUNK=1024 \
      -DMRBBC_POOL_SMALL=256 -I"$onig_inc" -o "$work/pool_return_test" "$rt/pool_return_test.c" "$rt/mrbrt.c" "$onig_lib" -lm || exit 1
    "$work/pool_return_test" > /dev/null || exit 1
  done
  # a counting runtime with the host's process and file calls (the Wio's flags) compiles
  cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -DMRBBC_HOST_IO=1 -DMRBBC_RC=1 -DMRBBC_RC_DEFERRED=1 -DMRBBC_RC_COLLECT=1 \
    -DMRBBC_STABLE_LOOKUP=1 -I"$onig_inc" -fsyntax-only "$rt/mrbrt.c" || exit 1
  # the cycle report (cycle_test.c): the dead groups of objects that refer to each other, printed at the collection
  cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=8 -DMRBBC_RC_CYCLES=1 -I"$onig_inc" -o "$work/cycle_test" "$rt/cycle_test.c" "$rt/mrbrt.c" "$onig_lib" -lm || exit 1
fi

fail=0
# mrbrt_crmath.c (the sin, cos, atan2, hypot and pow of a runtime on a target that is not hosted, such as the Wio Terminal):
# crmath_test.c against the host's libm, and, with arm-none-eabi-gcc and qemu-system-arm, the same bits on a Cortex-M4F
# (a hash of the results over random arguments, from the host and from the tests/mrbbc/cortex-m4 test ELF under qemu).
if ! wait "$crmath_pid"; then
  echo "FAIL crmath_test: the build failed"
  fail=1
elif ! "$work/crmath_test"; then
  echo "FAIL crmath_test"
  fail=1
elif command -v arm-none-eabi-gcc > /dev/null && command -v qemu-system-arm > /dev/null; then
  m4=$root/tests/mrbbc/cortex-m4
  cpu="-mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16"
  # shellcheck disable=SC2086
  if arm-none-eabi-gcc $cpu -std=c99 -Os -ffunction-sections -fdata-sections -Wall -Wextra -Werror -DCRMATH_TEST_HASH_ONLY \
       -c -o "$work/crmath_test_m4.o" "$rt/crmath_test.c" &&
     arm-none-eabi-gcc $cpu -std=c99 -Os -Wall -Wextra -Werror -c -o "$work/startup.o" "$m4/startup.c" &&
     arm-none-eabi-gcc $cpu --specs=rdimon.specs -nostartfiles -Wl,--wrap=_sbrk -T "$m4/cortex-m4.ld" -Wl,--gc-sections \
       -o "$work/crmath_test.elf" "$work/startup.o" "$work/crmath_test_m4.o" -lm; then
    want=$("$work/crmath_test" hash 4000)
    got=$("$m4/qemu.sh" "$work/crmath_test.elf")
    if [ "$got" = "$want" ]; then
      echo "crmath_test on the Cortex-M4F (qemu-system-arm): the host's bits ($got)"
    else
      echo "FAIL crmath_test on the Cortex-M4F: [$got], the host gives [$want]"
      fail=1
    fi
  else
    echo "FAIL crmath_test on the Cortex-M4F: the build failed"
    fail=1
  fi
else
  echo "crmath_test on the Cortex-M4F: skipped (needs arm-none-eabi-gcc and qemu-system-arm)"
fi

for th in "" 1; do
  label=${th:-default}
  if ! got=$(MRBBC_GC_THRESHOLD=$th "$work/gc_test" 2>&1); then
    echo "FAIL gc_test (threshold $label): $got"
    fail=1
    continue
  fi
  echo "gc_test (threshold $label): $got"
done
if ! got=$("$work/str_borrow_test" 2>&1); then
  echo "FAIL str_borrow_test: $got"
  fail=1
else
  echo "$got"
fi
for th in "" 1; do
  if ! got=$(MRBBC_GC_THRESHOLD=$th "$work/str_view_test" 2>&1); then
    echo "FAIL str_view_test (threshold ${th:-default}): $got"
    fail=1
  else
    echo "$got (threshold ${th:-default})"
  fi
done
# WeakRef (weak_test.c): the references see their objects collected, and the strong ones hold immediates (docs/notes/mrbbc-weakref.md)
for th in "" 1; do
  label=${th:-default}
  if ! got=$(MRBBC_GC_THRESHOLD=$th "$work/weak_test" 2>&1); then
    echo "FAIL weak_test (threshold $label): $got"
    fail=1
    continue
  fi
  echo "weak_test (threshold $label): $got"
done
if [ "${MRBBC_VALUE:-8}" = 8 ]; then
  if ! got=$("$work/rc_test" 2>&1); then
    echo "FAIL rc_test: $got"
    fail=1
  else
    echo "rc_test: $got"
  fi
  if ! got=$("$work/rc_test_free" 2>&1); then
    echo "FAIL rc_test (counts freeing): $got"
    fail=1
  else
    echo "rc_test (counts freeing): $got"
  fi
  for t in rc_only_test rc_only_test_backup rc_deferred_test rc_deferred_test_backup cycle_free_test rc_collect_test cycle_free_test_narrow rc_only_test_narrow; do
    if ! got=$(MRBBC_GC_STATS=2 "$work/$t" 2>&1); then
      echo "FAIL $t: $got"
      fail=1
    elif ! printf '%s\n' "$got" | grep -q 'early 0, lost 0; unreachable with a count 0)'; then
      echo "FAIL $t: the counts missed objects: $got"
      fail=1
    else
      echo "$(printf '%s\n' "$got" | tail -1)"
    fi
  done
  got=$("$work/rc_neg_test" 2>&1)
  case $got in
    *"RC undercount"*) echo "rc_neg_test: the dropped count is reported" ;;
    *) echo "FAIL rc_neg_test: expected an RC undercount, got [$got]"; fail=1 ;;
  esac
  got=$("$work/cycle_test" 2>&1)
  if [ "$(printf '%s\n' "$got" | grep -c 'RC cycle of')" != 1 ] ||
     ! printf '%s\n' "$got" | grep -q 'RC cycle of 2 objects: Object -@peer-> Object$'; then
    echo "FAIL cycle_test: $got"
    fail=1
  else
    echo "cycle_test: ok"
  fi
fi

if ! wait "$cons_pid"; then
  echo "FAIL gc_test (conservative): the build failed"
  fail=1
else
  for th in "" 1; do
    if ! got=$(MRBBC_GC_THRESHOLD=$th "$work/gc_test_cons" 2>&1); then
      echo "FAIL gc_test (conservative, threshold ${th:-default}): $got"
      fail=1
    else
      echo "gc_test (conservative, threshold ${th:-default}): $got"
    fi
  done
fi
if ! wait "$cons8_pid"; then
  echo "FAIL gc_test (conservative, 8-byte cells): the build failed"
  fail=1
elif ! got=$("$work/gc_test_cons8" 2>&1); then
  echo "FAIL gc_test (conservative, 8-byte cells): $got"
  fail=1
else
  echo "gc_test (conservative, 8-byte cells): $got"
fi
if [ -n "$narrow_pid" ]; then
  if ! wait "$narrow_pid"; then
    echo "FAIL gc_test (narrow header): the build failed"
    fail=1
  else
    for th in "" 1; do
      if ! got=$(MRBBC_GC_THRESHOLD=$th "$work/gc_test_narrow" 2>&1); then
        echo "FAIL gc_test (narrow header, threshold ${th:-default}): $got"
        fail=1
      else
        echo "gc_test (narrow header, threshold ${th:-default}): $got"
      fi
    done
  fi
fi
if ! wait "$blocks_pid"; then
  echo "FAIL gc_test (chunks from blocks): the build failed"
  fail=1
else
  for th in "" 1; do
    if ! got=$(MRBBC_GC_THRESHOLD=$th "$work/gc_test_blocks" 2>&1); then
      echo "FAIL gc_test (chunks from blocks, threshold ${th:-default}): $got"
      fail=1
    else
      echo "gc_test (chunks from blocks, threshold ${th:-default}): $got"
    fi
  done
fi
if ! wait "$small_pid"; then
  echo "FAIL gc_test (small symbol table): the build failed"
  fail=1
elif ! got=$("$work/gc_test_small" 2>&1); then
  echo "FAIL gc_test (small symbol table): $got"
  fail=1
else
  echo "gc_test (small symbol table): $got"
fi

# The fibers (fiber_test.c): heap stacks (the default), mmap with a guard page, and swapcontext; a fiber that overflows its
# stack must abort with "fiber stack overflow". 32-bit Arm (the Thumb-2 switch) is fiber_arm.sh's, under qemu-arm.
for i in "${!fiber_cfgs[@]}"; do
  cfg=${fiber_cfgs[$i]}
  label=${cfg:-heap stacks}
  if ! wait "${fiber_pids[$i]}"; then
    echo "FAIL fiber_test ($label): the build failed"
    fail=1
    continue
  fi
  for th in "" 1; do
    if ! got=$(MRBBC_GC_THRESHOLD=$th "$work/fiber_test_$i" 2>&1); then
      echo "FAIL fiber_test ($label, threshold ${th:-default}): $got"
      fail=1
    fi
  done
done
wait "$overflow_pid" || fail=1
case "$("$work/fiber_overflow" overflow 2>&1)" in
  *"fiber stack overflow"*) echo "fiber_test: ok (heap stacks, guard page, ucontext; the overflow is found)" ;;
  *) echo "FAIL fiber_test overflow: the overflow was not reported"; fail=1 ;;
esac

# The native mrbgem methods (mruby_compat): the C++ test in this value layout, and under forced collection (started above)
for i in "${!native_stress[@]}"; do
  stress=${native_stress[$i]}
  if ! wait "${native_pids[$i]}"; then
    echo "FAIL native gem test (value ${MRBBC_VALUE:-8}, ${native_gc[$i]}, GC stress ${stress:-off}):"
    cat "$work/native_$i.txt"
    fail=1
  else
    echo "native gem test (value ${MRBBC_VALUE:-8}, ${native_gc[$i]}, GC stress ${stress:-off}): $(tail -1 "$work/native_$i.txt")"
  fi
done

# A String that is a mapped file (map_test.c, mrbbc_str_map_file): stores and splices in place, a child's, no growth, its end
if [ "${MRBBC_VALUE:-8}" = 8 ] && [ "$(uname -s)" = Linux ]; then
  if cc -std=c99 -D_GNU_SOURCE -Wall -Wextra -Werror -O1 -DMRBBC_VALUE=8 -I"$onig_inc" -I"$rt" -o "$work/map_test" "$rt/map_test.c" "$rt/mrbrt.c" "$onig_lib" -lm; then
    for th in "" 1; do
      if got=$(MRBBC_GC_THRESHOLD=$th "$work/map_test" "$work/map_test.bin" 2>&1); then echo "$got (threshold ${th:-default})"
      else echo "FAIL map_test (threshold ${th:-default}): $got"; fail=1
      fi
    done
  else
    echo "FAIL map_test: build"; fail=1
  fi
fi

# Worker threads (worker_test.c, -DMRBBC_THREADS=1; the 8-byte layout's walking pool on a host with pthreads): workers read the
# starter's Array and return objects of their own heaps, which the starter then collects as its own; and the same under
# ThreadSanitizer where the compiler has it (a report is a failure).
if [ "${MRBBC_VALUE:-8}" = 8 ] && [ "$(uname -s)" = Linux ]; then
  wflags=(-std=c99 -Wall -Wextra -Werror -O1 -DMRBBC_VALUE=8 -DMRBBC_THREADS=1 -I"$onig_inc" -I"$rt" -pthread)
  if cc "${wflags[@]}" -o "$work/worker_test" "$rt/worker_test.c" "$rt/mrbrt.c" "$onig_lib" -lm; then
    for th in "" 4096; do
      if got=$(MRBBC_GC_THRESHOLD=$th "$work/worker_test" 2>&1); then echo "$got (threshold ${th:-default})"
      else echo "FAIL worker_test (threshold ${th:-default}): $got"; fail=1
      fi
    done
  else
    echo "FAIL worker_test: build"; fail=1
  fi
  if echo 'int main(void){return 0;}' | cc -x c -fsanitize=thread -o "$work/tsan_probe" - 2> /dev/null && "$work/tsan_probe"; then
    if cc "${wflags[@]}" -g -fsanitize=thread -o "$work/worker_test_tsan" "$rt/worker_test.c" "$rt/mrbrt.c" "$onig_lib" -lm &&
       got=$("$work/worker_test_tsan" 2>&1) && ! printf '%s' "$got" | grep -q 'WARNING: ThreadSanitizer'; then
      echo "worker_test under ThreadSanitizer: ok"
    else
      echo "FAIL worker_test under ThreadSanitizer: $(printf '%s' "$got" | grep -m 3 -A 3 'WARNING\|FAILED')"; fail=1
    fi
  else
    echo "worker_test under ThreadSanitizer: skipped (no -fsanitize=thread here)"
  fi
fi
if [ "$fail" -ne 0 ]; then
  echo "mrbbc-runtime: FAILED"
  exit 1
fi
echo "mrbbc-runtime: gc_test passes with the automatic threshold and with MRBBC_GC_THRESHOLD=1"
