#!/usr/bin/env bash
# mruby 4.0 bytecode -> Path B IR (tools/mrbbc/mrb_lower.cpp), end to end, for the lowered subset.
#
# Each program is compiled by mrbc_rb (bc2cpp/tools/mrbc_rb, the Ruby RITE emitter; it needs Prism 1.9.0), lowered
# (mrbbc_lower), emitted to QBE IL by
# scripts/pathb-qbe-emit.rb (run by scripts/mrb.rb), assembled by QBE, linked with the runtime in tests/mrbbc/runtime, and
# run. Three kinds of program:
#   lower/*.rb       the value the program returns (its last line is one expression) is printed the way mruby's p prints
#                    it. The reference is the pinned mruby run on the same file with that last line replaced by p(...).
#   lower/rterr/*.rb an uncaught runtime error: the exit status is 1 and the last stderr line, after its "file:line: "
#                    prefix, equals the mruby's (the class in parentheses included).
#   lower/err/*.rb   a program with an opcode, operand form or table the producer does not lower yet. It is refused: the
#                    lowering exits 3, writes "refused:" on stderr and nothing on stdout. --report-all lists that
#                    refusal first (and every one, as err/NAME.report says when it exists); it lists none for lower/*.rb.
# Generated value programs cover the EXT prefixes: registers past 255 (EXT1), and symbols, strings and method bodies past
# 255 in one irep (EXT2, and the TCLASS/METHOD/DEF form of a def past child 255, SCLASS/METHOD/DEF for a `def self.x`).
# A program that is refused never reaches the emitter, so a refusal is not a silent miscompile.
#
#   tests/mrbbc/lower/run.sh
# MRBBC_LOWER_ONLY=PATTERN runs only the programs whose name (without .rb) matches the shell pattern.
# MRBBC_VALUE selects the value layout (8, the default; 4 or 16): the lowering's --value and the runtime's MRBBC_VALUE.
# MRBBC_LOWER_FLAGS goes to the lowering of each value and runtime-error program (for example "--no-ic --sym-ids", the
# Wio firmware's forms).
# MRBBC_GC_THRESHOLD=1 collects before every allocation (GC stress) in the programs under test (not in the emitters, which
# scripts/mrb.rb may run as mrbbc-compiled programs too); RT_CFLAGS goes to the runtime's compile and the link
# (for example -DMRBBC_GC_CONSERVATIVE=1, or -fsanitize=address; -DMRBBC_SEPARATE_GEMS=1 compiles the gem parts apart).
# RT_LIBS goes to the end of each program's link (for -DMRBBC_GC_MMTK=1: tools/mmtk-mrbbc's archive -lpthread -ldl; or
# tests/mrbbc/mmtk/run.sh, which builds the archive and sets both).
# MRBBC_BACKEND=c emits C instead of QBE IL (scripts/pathb-c-emit.rb) and compiles it with $CC (cc; -std=c99 -O1, warnings
# as errors; MRBBC_C_CFLAGS replaces -O1; MRBBC_C_EMIT_FLAGS goes to the C emitter). MRBBC_TARGET=armhf (implies the C backend) lowers for ILP32 (--pointer=4),
# cross-compiles the program, the runtime and Onigmo for 32-bit Arm Linux in Thumb-2 (arm-linux-gnueabihf-gcc, static)
# and runs each program under qemu-arm; it skips (77) without those tools. MRBBC_TARGET=cortex-m4 is a Cortex-M4F
# (tests/mrbbc/cortex-m4; the Wio Terminal's part): ILP32, arm-none-eabi-gcc with newlib (-Os), each program linked to
# 512 KiB of flash and 192 KiB of SRAM (cortex-m4.ld) with the runtime trimmed to it (-DMRBBC_NO_REGEXP=1 and the builtin
# codes it reaches; NAME.regexp next to a program keeps the whole runtime and Onigmo for a program that makes a Regexp), run on qemu-system-arm's
# mps2-an386 with semihosting (cortex-m4/qemu.sh). QBE is not needed by the C backend.
# MRBBC_BACKEND=nfcast-rb runs each lowered program in nfcast-rb, the IR interpreter (lib/ast/rb, docs/notes/nfcast-rb.md),
# instead of compiling it: the same IR, the same runtime and the same references (the host executable is built by
# scripts/nfcast-rb-build.rb with NFCAST_RB_UNHOSTED=1, or taken from NFCAST_RB; QBE is not needed).
# NAME.want next to a program (lower/NAME.rb or lower/rterr/NAME.rb) is its expected output (for a value program, its stdout;
# for an uncaught error, its last stderr line after the "file:line: " prefix) instead of the pinned mruby's run: for a program
# that mruby cannot run or answers differently. WANT.md, next to this script, says why each one has it.
# NAME.flags next to a program holds more mrbbc_lower options for it (prune_uncalled*: --prune-uncalled; @dir@ is its directory);
# err/NAME.flags is the same for a refused program;
# MRBBC_LOWER_FLAGS=--prune-uncalled checks that pruning changes no program's result.
# Exit 77 (skip) when mrbc, the mruby interpreter or QBE is missing.
set -u
root=$(cd "$(dirname "$0")/../../.." && pwd)
src=$root/tools/mrbbc
rt=$root/tests/mrbbc/runtime
dir=$root/tests/mrbbc/lower
# mrbc_rb starts once per program: when MRBC is not given, it runs under the fast Ruby start (--disable-gems and the
# bundle's load path when this suite runs under bundle exec; bc2cpp/tools/script_world/reference_ruby.rb): ~80 ms, not ~190.
mrbc_cmd=()
mrbc_batch=
if [ -z "${MRBC:-}" ]; then
  MRBC=$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb
  eval "mrbc_cmd=($(ruby "$root/bc2cpp/tools/script_world/reference_ruby.rb"))" || exit 1
  # the programs are compiled up front by bin/mrbc_rb_batch (mrbc_rb in-process, one Ruby per job; see "precompile" below)
  mrbc_batch=$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb_batch
fi
mrbc() { "${mrbc_cmd[@]}" "$MRBC" "$@"; }
# No C mrbc fallback: a program that mrbc_rb cannot compile fails the suite, rather than being compiled by another tool.
export MRBC_FALLBACK=${MRBC_FALLBACK:-/nonexistent}
MRUBY=${MRUBY:-$root/build/mruby-tool/bin/mruby}
# The code generator behind the emitter of QBE's IL (tools/pathb-cg)
CODEGEN=$root/scripts/mrbbc-codegen
# The QBE emitter: its native mrbbc build when one is built and fresh (scripts/setup-mrbbc-scripts.rb
# --script=pathb-qbe-emit), resolved once here instead of through scripts/mrb.rb's Ruby start for every program; else
# scripts/mrb.rb, which runs it under CRuby. The native emitter is itself an mrbbc program: the runtime settings meant for the
# programs under test (MRBBC_GC_THRESHOLD=1 collects before every allocation, MRBBC_GC_STATS prints to stderr) are not its.
qbe_emit_exe=$("$root/scripts/mrb.rb" --which "$root/scripts/pathb-qbe-emit.rb") || exit 1
qbe_emit() {
  if [ -n "$qbe_emit_exe" ]; then
    env -u MRBBC_GC_THRESHOLD -u MRBBC_GC_STATS "$qbe_emit_exe" "$@"
  else
    env -u MRBBC_GC_THRESHOLD -u MRBBC_GC_STATS "$root/scripts/mrb.rb" "$root/scripts/pathb-qbe-emit.rb" "$@"
  fi
}
# The C emitter of MRBBC_BACKEND=c, the same way: its native build (--script=pathb-c-emit) when built and fresh, else
# scripts/mrb.rb under CRuby.
c_emit_exe=$("$root/scripts/mrb.rb" --which "$root/scripts/pathb-c-emit.rb") || exit 1
c_emit() {
  if [ -n "$c_emit_exe" ]; then
    # shellcheck disable=SC2086
    env -u MRBBC_GC_THRESHOLD -u MRBBC_GC_STATS "$c_emit_exe" ${MRBBC_C_EMIT_FLAGS:-} "$@"
  else
    # shellcheck disable=SC2086
    env -u MRBBC_GC_THRESHOLD -u MRBBC_GC_STATS "$root/scripts/mrb.rb" "$root/scripts/pathb-c-emit.rb" ${MRBBC_C_EMIT_FLAGS:-} "$@"
  fi
}
VALUE=${MRBBC_VALUE:-8}
RT_CFLAGS=${RT_CFLAGS:-}
RT_LIBS=${RT_LIBS:-}
TARGET=${MRBBC_TARGET:-host}
BACKEND=${MRBBC_BACKEND:-qbe}
C_CFLAGS=${MRBBC_C_CFLAGS:--O1}
CC=${CC:-cc}
POINTER=8
RUN=
case $TARGET in
  host) ;;
  armhf)
    BACKEND=c
    CC=arm-linux-gnueabihf-gcc
    POINTER=4
    RUN=qemu-arm
    ARM_ARCH="-mthumb -march=armv7-a+fp -mfloat-abi=hard"
    for tool in arm-linux-gnueabihf-gcc qemu-arm; do
      if ! command -v "$tool" > /dev/null; then
        echo "mrbbc-lower: skipped (MRBBC_TARGET=armhf needs $tool)"
        exit 77
      fi
    done
    ;;
  cortex-m4)
    BACKEND=c
    CC=arm-none-eabi-gcc
    POINTER=4
    RUN=$root/tests/mrbbc/cortex-m4/qemu.sh
    ARM_ARCH="-mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16 -Os -ffunction-sections -fdata-sections"
    C_CFLAGS=${MRBBC_C_CFLAGS:--Os}
    for tool in arm-none-eabi-gcc qemu-system-arm; do
      if ! command -v "$tool" > /dev/null; then
        echo "mrbbc-lower: skipped (MRBBC_TARGET=cortex-m4 needs $tool)"
        exit 77
      fi
    done
    ;;
  *) echo "mrbbc-lower: MRBBC_TARGET is host, armhf or cortex-m4, not $TARGET" >&2; exit 2 ;;
esac
case $BACKEND in qbe | c | nfcast-rb) ;; *) echo "mrbbc-lower: MRBBC_BACKEND is qbe, c or nfcast-rb, not $BACKEND" >&2; exit 2 ;; esac
[ "$BACKEND" = nfcast-rb ] && [ "$TARGET" != host ] && { echo "mrbbc-lower: MRBBC_BACKEND=nfcast-rb runs on the host only" >&2; exit 2; }
# the target's compile flags (empty on the host); the link of a cross build is static, so qemu-arm needs no sysroot
LOWER_FLAGS=${MRBBC_LOWER_FLAGS:-}
# a counting runtime (the verifier, or MRBBC_RC) counts the register copies too (bc2cpp's backend.rb passes the same flag
# for RT_CFLAGS naming it)
RC_COUNTS=
# (MRBBC_RC_DEFERRED: frames hold no counts, so only the heap stores of the lowered code count)
case " $RT_CFLAGS " in
  *-DMRBBC_RC_DEFERRED=1*) RC_COUNTS=--rc-heap-counts LOWER_FLAGS="$LOWER_FLAGS --rc-heap-counts" ;;
  *MRBBC_RC_VERIFY* | *-DMRBBC_RC=1*) RC_COUNTS=--rc-counts LOWER_FLAGS="$LOWER_FLAGS --rc-counts" ;;
esac
TFLAGS=${ARM_ARCH:-}
LFLAGS=
[ "$TARGET" = armhf ] && LFLAGS=-static
work=${TMPDIR:-/tmp}/mrbbc-lower.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT

if [ ! -x "$MRBC" ] || [ ! -x "$MRUBY" ] || { [ "$BACKEND" = qbe ] && ! "$CODEGEN" --check; }; then
  echo "mrbbc-lower: skipped (needs mrbc at $MRBC, the mruby interpreter at $MRUBY and a code generator)"
  exit 77
fi

# The lowerer under test (build_lower.sh: -O1, warnings as errors; a build of the same sources is kept and copied), built
# in the background while the runtime, the nfcast-rb host and the programs' RITE are made; waited for before the programs.
"$dir/build_lower.sh" "$work/lower" &
lower_pid=$!
nfcast_pid=
rt_pid=
# Naraku (the Regexp of mrbrt.c), built as a static library by naraku.sh: its include directory and the archive
if [ "$TARGET" = armhf ]; then
  onig_out=$(MRBBC_NARAKU_HOST=arm-linux-gnueabihf CFLAGS="-O2 $ARM_ARCH" "$rt/naraku.sh" "$root/build/mrbbc-naraku-armhf") || exit 1
elif [ "$TARGET" = cortex-m4 ]; then
  # Naraku's compiler and Unicode tables exceed the 512 KiB flash, so cortex-m4 runs only the MRBBC_NO_REGEXP=1 subset
  # (programs without a .regexp marker); skip building libnaraku.a and compile the unused fallback mrbrt.o without it.
  onig_inc=$rt
  onig_lib=
  RT_CFLAGS="$RT_CFLAGS -DMRBBC_NO_REGEXP=1"
  # shellcheck disable=SC2086
  $CC $ARM_ARCH -std=c99 -Wall -Wextra -Werror -c -o "$work/startup.o" "$root/tests/mrbbc/cortex-m4/startup.c" || exit 1
  LFLAGS="--specs=rdimon.specs -nostartfiles -Wl,--wrap=_sbrk -T $root/tests/mrbbc/cortex-m4/cortex-m4.ld -Wl,--gc-sections $work/startup.o"
else
  onig_out=$("$rt/naraku.sh") || exit 1
fi
if [ "$TARGET" != cortex-m4 ]; then
  onig_inc=$(printf '%s\n' "$onig_out" | sed -n 1p)
  onig_lib=$(printf '%s\n' "$onig_out" | sed -n 2p)
fi
if [[ " $RT_CFLAGS " == *" -DMRBBC_SEPARATE_GEMS=1 "* ]]; then
  # the runtime's gem parts compiled apart (docs/notes/mrbbc-pathb.md, "The runtime's gem parts"), then linked into the one
  # object the programs link (a relocatable link: each part's strong definitions take the place of mrbrt.c's weak ones)
  # (the parts compiled at once; any failure fails the suite, as before)
  parts=()
  part_pids=()
  for src in "$rt/mrbrt.c" "$rt"/mrbrt_gem_*.c; do
    obj="$work/rt_$(basename "$src" .c).o"
    # shellcheck disable=SC2086
    $CC $TFLAGS -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE="$VALUE" $RT_CFLAGS -I"$onig_inc" -c -o "$obj" "$src" &
    part_pids+=($!)
    parts+=("$obj")
  done
  for pid in "${part_pids[@]}"; do wait "$pid" || exit 1; done
  # shellcheck disable=SC2086
  $CC $TFLAGS -r -nostdlib -o "$work/mrbrt.o" "${parts[@]}" || exit 1
else
  # (about 12 s on one core: in the background, beside the lowerer's build and the programs' RITE; waited for before the programs)
  # shellcheck disable=SC2086
  $CC $TFLAGS -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE="$VALUE" $RT_CFLAGS -I"$onig_inc" -c -o "$work/mrbrt.o" "$rt/mrbrt.c" &
  rt_pid=$!
fi
# shellcheck disable=SC2086
$CC $TFLAGS -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE="$VALUE" $RT_CFLAGS -c -o "$work/driver.o" "$rt/driver.c" || exit 1
if [ "$BACKEND" = nfcast-rb ]; then
  [ "$VALUE" = 8 ] || { echo "mrbbc-lower: MRBBC_BACKEND=nfcast-rb needs MRBBC_VALUE=8" >&2; exit 2; }
  if [ -z "${NFCAST_RB:-}" ]; then
    NFCAST_RB=$work/nfcast-rb
    # the runtime as the suite's programs link it: without libuv (the *_unhosted programs check its NotImplementedError)
    # (in the background, with the lowerer; waited for before the programs)
    NFCAST_RB_UNHOSTED=1 ruby "$root/scripts/nfcast-rb-build.rb" "$NFCAST_RB" > /dev/null &
    nfcast_pid=$!
  fi
fi

# cc_obj OBJ ARGS...: compile to OBJ; with MRBBC_THUMB_OUTLINE=1 (cortex-m4) through scripts/thumb-outline.rb, which
# moves repeated instruction sequences of the assembly out of line.
cc_obj() {
  local obj=$1
  shift
  if [ "${MRBBC_THUMB_OUTLINE:-0}" != 1 ] || [ "$TARGET" != cortex-m4 ]; then
    $CC "$@" -c -o "$obj"
    return
  fi
  # shellcheck disable=SC2086
  $CC "$@" -S -o "$obj.s" && ruby "$root/scripts/thumb-outline.rb" --cc="$CC $TFLAGS" -o "$obj.ol.s" "$obj.s" \
    && $CC $TFLAGS -c -o "$obj" "$obj.ol.s"
}

# build SRC NAME: the program binary in $work/NAME, or the failing step's message on stdout (status 1).
build() {
  local rb=$1 base=$2
  # precompiled (mrbc_rb_batch), or compiled here: a program the batch did not compile gets mrbc_rb's own run and message
  [ -s "$work/$base.rite" ] || mrbc -o "$work/$base.rite" "$rb" > /dev/null 2>&1 || { echo "mrbc refused the program"; return 1; }
  local flags=$LOWER_FLAGS
  # (@dir@ in a .flags file: the program's directory, for an option that names a file next to it)
  [ -f "${rb%.rb}.flags" ] && flags="$flags $(sed "s|@dir@|$(dirname "$rb")|g" "${rb%.rb}.flags")"
  # a moving collector (MRBBC_GC_MMTK) keeps no global that holds an object: the constant slots and closed constants are left out
  case "$RT_CFLAGS" in *MRBBC_GC_MMTK=1*) flags="$(printf '%s\n' "$flags" | sed -E 's/--(static-const|closed-consts)( |$)//g; s/--(static-const-only|closed-native|closed-host)=[^ ]*//g') --no-closed-consts --no-static-const" ;; esac
  # shellcheck disable=SC2086
  "$work/lower" --value="$VALUE" --pointer="$POINTER" $flags "$work/$base.rite" > "$work/$base.ir" 2> "$work/$base.err" \
    || { echo "lowering: $(cat "$work/$base.err")"; return 1; }
  # ALLOC_ORDER: the IR is the same under a malloc whose addresses go the other way (alloc_so, below)
  if [ -n "$alloc_so" ]; then
    # shellcheck disable=SC2086
    LD_PRELOAD=$alloc_so "$work/lower" --value="$VALUE" --pointer="$POINTER" $flags "$work/$base.rite" > "$work/$base.ir2" 2> /dev/null
    cmp -s "$work/$base.ir" "$work/$base.ir2" || { echo "lowering: the IR depends on the allocator (another under alloc_reverse.c)"; return 1; }
    rm -f "$work/$base.ir2"
  fi
  # a line begins with "(" only where a top-level form does: the emitters' --stream splits the IR there
  if grep -nvE '^([^(]|$|\((ir-module|producer|abi-type|global|data|function)[ )])' "$work/$base.ir" > "$work/$base.err"; then
    echo "a form inside a function begins a line: $(head -n 1 "$work/$base.err" | cut -c1-200)"; return 1
  fi
  if [ "$BACKEND" = nfcast-rb ]; then
    # the program is the interpreter on the IR (its compiled tier off), printing the value the way driver.c does
    printf '#!/bin/sh\nNFCAST_RB_TIER=off NFCAST_RB_PRINT_VALUE=1 exec "%s" "%s" "$@"\n' "$NFCAST_RB" "$work/$base.ir" > "$work/$base"
    chmod +x "$work/$base"
    return 0
  fi
  if [ "$BACKEND" = c ]; then
    c_emit "$work/$base.ir" > "$work/$base.c" 2> "$work/$base.err" \
      || { echo "emitter: $(cat "$work/$base.err")"; return 1; }
    # shellcheck disable=SC2086
    cc_obj "$work/$base.o" $TFLAGS -std=c99 -Wall -Wextra -Werror $C_CFLAGS -DMRBBC_VALUE="$VALUE" $RT_CFLAGS -I"$rt" \
      "$work/$base.c" 2> "$work/$base.err" || { echo "cc: $(head -n 5 "$work/$base.err")"; return 1; }
    local rt_obj=$work/mrbrt.o rt_link=()
    [ -n "$onig_lib" ] && rt_link=("$onig_lib")
    if [ "$TARGET" = cortex-m4 ] && [ ! -f "${rb%.rb}.regexp" ]; then
      # the Wio's runtime, trimmed to this program (-DMRBBC_NO_REGEXP=1 and the builtin codes the program reaches, from
      # scripts/mrbbc-used-builtins.rb): no Onigmo in the link, so the flash holds the program and what it uses. A program
      # that makes a Regexp (NAME.regexp next to it) links the whole runtime instead.
      ruby "$root/scripts/mrbbc-used-builtins.rb" "$work/$base.ir" "$rt" > "$work/$base.used.h" 2> "$work/$base.err" \
        || { echo "used builtins: $(head -n 5 "$work/$base.err")"; return 1; }
      # The trimmed mrbrt.o is kept by what the compiler would read: a profile of this target's run gave its compile 86% of
      # the time (15-23 s a fixture at -Os; no two of 23 fixtures had the same used.h). The key is a digest of the preprocessed
      # source (-E -P, 0.07 s), the compiler's version and the flags, so an object is taken only for the same code. In
      # $work it serves the fixtures of one run that reach the same builtins; MRBBC_RT_OBJ_CACHE names a directory that
      # outlives the run (CI keeps it between runs: a run that changed nothing the runtime is made of compiles none). An
      # object that is used is touched, and a compile leaves .changed there, for the caller to prune and save by.
      local rt_dir=${MRBBC_RT_OBJ_CACHE:-$work/rt_cache} rt_key
      mkdir -p "$rt_dir"
      # shellcheck disable=SC2086
      rt_key=$({ $CC --version | head -n 1
                 echo "$TFLAGS -std=c99 -DMRBBC_VALUE=$VALUE $RT_CFLAGS -DMRBBC_NO_REGEXP=1 outline=${MRBBC_THUMB_OUTLINE:-0}"
                 [ "${MRBBC_THUMB_OUTLINE:-0}" != 1 ] || cat "$root/scripts/thumb-outline.rb"
                 $CC $TFLAGS -std=c99 -DMRBBC_VALUE="$VALUE" $RT_CFLAGS -DMRBBC_NO_REGEXP=1 -include "$work/$base.used.h" -I"$rt" \
                   -E -P "$rt/mrbrt.c" 2> /dev/null; } | sha256sum | cut -d' ' -f1)
      rt_obj="$rt_dir/$rt_key.o"
      if [ -f "$rt_obj" ]; then
        touch "$rt_obj"
      else
        # shellcheck disable=SC2086
        cc_obj "$work/$base.rt.o" $TFLAGS -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE="$VALUE" $RT_CFLAGS -DMRBBC_NO_REGEXP=1 \
          -include "$work/$base.used.h" -I"$rt" "$rt/mrbrt.c" 2> "$work/$base.err" \
          || { echo "trimmed runtime: $(head -n 5 "$work/$base.err")"; return 1; }
        mv -f "$work/$base.rt.o" "$rt_obj"
        : > "$rt_dir/.changed"
      fi
      rt_link=()
    fi
    # shellcheck disable=SC2086
    $CC $TFLAGS $LFLAGS $RT_CFLAGS -o "$work/$base" "$work/$base.o" "$rt_obj" "$work/driver.o" "${rt_link[@]}" -lm $RT_LIBS \
      || { echo "link"; return 1; }
    return 0
  fi
  qbe_emit "$work/$base.ir" > "$work/$base.ssa" 2> "$work/$base.err" \
    || { echo "emitter: $(cat "$work/$base.err")"; return 1; }
  if [ -z "${QBE:-}" ] && [ "$TARGET" = host ]; then
    "$CODEGEN" --obj -o "$work/$base.o" "$work/$base.ssa" 2> "$work/$base.err" || { echo "codegen: $(cat "$work/$base.err")"; return 1; }
    # shellcheck disable=SC2086
    cc $RT_CFLAGS -o "$work/$base" "$work/$base.o" "$work/mrbrt.o" "$work/driver.o" "$onig_lib" -lm $RT_LIBS || { echo "link"; return 1; }
  else
    "$CODEGEN" "$work/$base.ssa" > "$work/$base.s" 2> "$work/$base.err" || { echo "codegen: $(cat "$work/$base.err")"; return 1; }
    # shellcheck disable=SC2086
    cc $RT_CFLAGS -o "$work/$base" "$work/$base.s" "$work/mrbrt.o" "$work/driver.o" "$onig_lib" -lm $RT_LIBS || { echo "link"; return 1; }
  fi
}

# value_ref SRC OUT: SRC with its last line replaced by p(LAST), the reference program.
value_ref() {
  local rb=$1 out=$2 last
  last=$(tail -n 1 "$rb")
  head -n -1 "$rb" > "$out"
  printf 'p(%s)\n' "$last" >> "$out"
}

# The generated programs: 200 locals with a sum (registers below 256), and a 100-deep nested sum over the locals,
# which needs registers past 255 (mrbc widens those with an EXT1 prefix).
wide_ok=$work/wide_locals.rb
wide_ext=$work/wide_ext.rb
: > "$wide_ok"
for i in $(seq 1 200); do echo "v$i = $i" >> "$wide_ok"; done
echo "v1 + v2 + v100 + v200" >> "$wide_ok"
cp "$wide_ok" "$wide_ext"
pre=; post=
for i in $(seq 1 100); do pre="$pre""v$i + ("; post=")$post"; done
echo "x = ${pre}v101${post}" >> "$wide_ext"
echo "x" >> "$wide_ext"
# A class of 300 methods (the defs past child 255 are TCLASS, METHOD and DEF, and their names EXT2 symbols) and three
# singleton ones after them (a `def self.x` past child 255 is SCLASS, METHOD and DEF), and a main
# program with 300 symbols and 300 strings, so that its sends, LOADSYM and STRING take EXT2 operands.
wide_sym=$work/wide_sym.rb
{
  echo "class S"
  for i in $(seq 0 299); do echo "  def s$i(x) = x + $i"; done
  for i in 0 1 2; do echo "  def self.k$i(x) = x * $((i + 2))"; done
  echo "  def via_k(x) = S.k1(x) + S.k2(x)"
  echo "end"
  echo "o = S.new"
  for i in $(seq 0 299); do echo "v = :w$i"; echo "t = \"str$i\""; done
  echo "[v, t, o.s0(1), o.s299(1), S.new.s150(2), [1, 2].first, :w299, S.k0(5), o.via_k(3), S.respond_to?(:k2), o.respond_to?(:k2)]"
} > "$wide_sym"
# Names past 64 KiB of the symbol table's blob (--sym-ids): some end others, and each is found again from a run-time string.
# The class's def rows are long enough to be searched by index (ROW_SEARCH_BY_INDEX).
wide_blob=$work/wide_blob.rb
tail_a=abcdefghijklmnopqrstuvwxyz_abcdefghijklmnopqrstuvwxyz
{
  echo "class W"
  for i in $(seq 0 99); do echo "  def m$i(x) = x + $i"; done
  echo "end"
  echo "w = W.new"
  echo "s = 0"
  echo "100.times { |i| s += w.__send__((\"m\" + i.to_s).to_sym, 1) if w.respond_to?(\"m\" + i.to_s) }"
  echo "s += 1000 if w.respond_to?(:xyz) || w.respond_to?(\"m100\")"
  echo "a = []"
  for i in $(seq 1000 2199); do echo "a << :n${i}_$tail_a << :z${i}"; done
  echo "a << :$tail_a << :_$tail_a << :xyz"
  echo "n = 0"
  echo "a.size.times { |i| n += 1 if a[i].to_s.to_sym == a[i] }"
  echo "t = \"$tail_a\""
  echo "[s, a.size, n, a[0].to_s, a[2397].to_s, a[2398].to_s, (\"n1777_\" + t).to_sym == a[1554], t.to_sym.to_s == t, (\"_\" + t).to_sym.to_s]"
} > "$wide_blob"
echo "--no-ic --sym-ids" > "$work/wide_blob.flags"
# A class body of 300 singleton defs under `private` (the `def self.m` past child 255 is LOADSELF, SCLASS, METHOD and DEF: a
# public singleton method of self), and an object's own singleton def past it.
wide_sdef=$work/wide_sdef.rb
{
  echo "class T"
  echo "  private"
  for i in $(seq 0 299); do echo "  def self.t$i(x) = x + $i"; done
  echo "  o = Object.new"
  echo "  def o.last = :last"
  echo "  LAST = o.last"
  echo "end"
  echo "[T.t0(1), T.t255(1), T.t299(1), T::LAST]"
} > "$wide_sdef"

jobs=${MRBBC_JOBS:-$(nproc 2>/dev/null || getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)}
case $jobs in ''|*[!0-9]*|0) jobs=1 ;; esac
running=0
wait_slot() {
  if [ "$jobs" -le 1 ]; then
    wait
    running=0
    return
  fi
  while [ "$running" -ge "$jobs" ]; do
    if [ "${BASH_VERSINFO[0]:-0}" -ge 5 ] || { [ "${BASH_VERSINFO[0]:-0}" -eq 4 ] && [ "${BASH_VERSINFO[1]:-0}" -ge 3 ]; }; then
      wait -n || true
      running=$((running - 1))
    else
      wait
      running=0
    fi
  done
}

run_value() {
  local rb=$1 res=$2 base msg report got want
  base=$(basename "$rb" .rb)
  if ! msg=$(build "$rb" "$base"); then printf 'FAIL %s: %s\n' "$base" "$msg" > "$res"; return 0; fi
  value_ref "$rb" "$work/$base.ref.rb"
  local flags=
  [ -f "${rb%.rb}.flags" ] && flags=$(grep -- --refuse-core-redef "${rb%.rb}.flags")
  if ! report=$("$work/lower" $flags --report-all "$work/$base.rite" 2> /dev/null) || [ -n "$report" ]; then
    printf 'FAIL %s: --report-all lists [%s]\n' "$base" "$(echo "$report" | head -n 1)" > "$res"; return 0
  fi
  got=$($RUN "$work/$base") || { printf 'FAIL %s: the program exited with status %s\n' "$base" "$?" > "$res"; return 0; }
  if [ -f "${rb%.rb}.want" ]; then
    want=$(cat "${rb%.rb}.want")
  else
    want=$("$MRUBY" "$work/$base.ref.rb") || { printf 'FAIL %s: the reference failed\n' "$base" > "$res"; return 0; }
  fi
  if [ "$got" != "$want" ]; then
    printf 'FAIL %s: got [%s], mruby gives [%s]\n' "$base" "$got" "$want" > "$res"
  else
    printf 'OK\n' > "$res"
  fi
}

run_rterr() {
  local rb=$1 res=$2 base msg status mstatus want got
  base=rterr_$(basename "$rb" .rb)
  if ! msg=$(build "$rb" "$base"); then printf 'FAIL %s: %s\n' "$base" "$msg" > "$res"; return 0; fi
  $RUN "$work/$base" > "$work/$base.out" 2> "$work/$base.stderr"; status=$?
  if [ -f "${rb%.rb}.want" ]; then
    mstatus=1
    # cut as the got line is, so a .want may hold a whole message with ": " in it ("missing keyword: :k")
    want=$(tail -n 1 "${rb%.rb}.want" | sed -E 's/.*: //')
  else
    "$MRUBY" "$rb" > "$work/$base.mout" 2> "$work/$base.mstderr"; mstatus=$?
    want=$(tail -n 1 "$work/$base.mstderr" | sed -E 's/.*: //')
  fi
  got=$(tail -n 1 "$work/$base.stderr" | sed -E 's/.*: //')
  if [ "$status" -ne 1 ] || [ "$mstatus" -ne 1 ] || [ "$got" != "$want" ] || [ -s "$work/$base.out" ]; then
    printf 'FAIL %s: got [%s] (status %s), mruby gives [%s] (status %s)\n' "$base" "$got" "$status" "$want" "$mstatus" > "$res"
  else
    printf 'OK\n' > "$res"
  fi
}

run_err() {
  local rb=$1 res=$2 base status first
  base=err_$(basename "$rb" .rb)
  [ -s "$work/$base.rite" ] || mrbc -o "$work/$base.rite" "$rb" > /dev/null 2>&1 ||
    { printf 'FAIL %s: mrbc refused the program\n' "$base" > "$res"; return 0; }
  # (err/NAME.flags: more options, as for a value program)
  local flags=
  [ -f "${rb%.rb}.flags" ] && flags=$(cat "${rb%.rb}.flags")
  # shellcheck disable=SC2086
  "$work/lower" $flags "$work/$base.rite" > "$work/$base.out" 2> "$work/$base.err"; status=$?
  if [ "$status" -ne 3 ] || ! grep -q '^refused: ' "$work/$base.err" || [ -s "$work/$base.out" ]; then
    printf 'FAIL %s: status %s, stderr [%s]\n' "$base" "$status" "$(head -n 1 "$work/$base.err")" > "$res"
    return 0
  fi
  # shellcheck disable=SC2086
  "$work/lower" $flags --report-all "$work/$base.rite" > "$work/$base.report" 2> /dev/null; status=$?
  first=$(head -n 1 "$work/$base.report" | sed -E 's/^[^:]*: //')
  if [ "$status" -ne 3 ] || [ "$first" != "$(head -n 1 "$work/$base.err")" ]; then
    printf 'FAIL %s: --report-all status %s, first [%s]\n' "$base" "$status" "$first" > "$res"
  elif [ -f "${rb%.rb}.report" ] && ! diff -u "${rb%.rb}.report" "$work/$base.report" > "$work/$base.diff"; then
    {
      cat "$work/$base.diff"
      printf 'FAIL %s: --report-all differs from %s.report\n' "$base" "$(basename "${rb%.rb}")"
    } > "$res"
  else
    printf 'OK\n' > "$res"
  fi
}

# precompile: mrbc_rb starts in ~80 ms and compiles a program in a few, so the suite's ~1200 starts were most of its Ruby time.
# mrbc_rb_batch compiles every program of the run (the same list and names as the loops below) with MrbcRb::Cli.run in
# $jobs Ruby processes, each a share of the list; a program it does not compile is left to build and run_err, which run
# mrbc_rb on it as before (so a refusal is reported the same way). The RITE bytes are the same as one mrbc_rb per program.
if [ -n "$mrbc_batch" ]; then
  : > "$work/mrbc_batch.list"
  # (the name by parameter expansion, here and in the loops below: $(basename) is two processes a program)
  for rb in "$dir"/*.rb "$wide_ok" "$wide_ext" "$wide_sym" "$wide_blob" "$wide_sdef" "$dir"/rterr/*.rb "$dir"/err/*.rb; do
    case $rb in
      "$dir"/rterr/*) base=${rb##*/}; base=rterr_${base%.rb} ;;
      "$dir"/err/*) base=${rb##*/}; base=err_${base%.rb} ;;
      *) base=${rb##*/}; base=${base%.rb} ;;
    esac
    [ -n "${MRBBC_LOWER_ONLY:-}" ] && case $base in $MRBBC_LOWER_ONLY) ;; *) continue ;; esac
    case $base in thread_ractor_*) case " $RT_CFLAGS " in *MRBBC_THREADS=1*) ;; *) continue ;; esac ;; esac  # (worker threads: mrbrt.c, "ThreadRactor")
  [ "$TARGET" = cortex-m4 ] && { [ -f "${rb%.rb}.regexp" ] || [ -f "${rb%.rb}.no_m4" ]; } && continue
    printf '%s\t%s\n' "$rb" "$work/$base.rite" >> "$work/mrbc_batch.list"
  done
  batch_pids=()
  for ((i = 0; i < jobs; i++)); do
    awk -v n="$jobs" -v i="$i" 'NR % n == i' "$work/mrbc_batch.list" | "${mrbc_cmd[@]}" "$mrbc_batch" &
    batch_pids+=($!)
  done
  wait "${batch_pids[@]}"
fi
wait "$lower_pid" || exit 1
[ -z "$rt_pid" ] || wait "$rt_pid" || exit 1
# ALLOC_ORDER: the lowering's output is a function of the program: not of where the allocator puts things (the ireps are one
# array in the file's order, mrb_rite.hpp's Module, so the many containers keyed by an irep's address iterate in program
# order). Each program is lowered a second time under alloc_reverse.c, a malloc that hands out addresses in the opposite
# order (LD_PRELOAD), and the two IRs are compared (build); lower/alloc_order.rb is a program whose instance variable
# layout differed that way. Not checked where the library cannot be built or loaded (alloc_so stays empty).
alloc_so=
if cc -O1 -shared -fPIC -o "$work/alloc_reverse.so" "$dir/alloc_reverse.c" 2> /dev/null &&
   LD_PRELOAD=$work/alloc_reverse.so ALLOC_REVERSE_SAY=1 "$work/lower" 2>&1 | grep -q '^alloc_reverse: in use$'; then
  alloc_so=$work/alloc_reverse.so
fi
[ -z "$nfcast_pid" ] || wait "$nfcast_pid" || exit 1

fail=0
n=0
val_res=()
for rb in "$dir"/*.rb "$wide_ok" "$wide_ext" "$wide_sym" "$wide_blob" "$wide_sdef"; do
  base=${rb##*/}; base=${base%.rb}
  [ -n "${MRBBC_LOWER_ONLY:-}" ] && case $base in $MRBBC_LOWER_ONLY) ;; *) continue ;; esac
  case $base in thread_ractor_*) case " $RT_CFLAGS " in *MRBBC_THREADS=1*) ;; *) continue ;; esac ;; esac  # (worker threads: mrbrt.c, "ThreadRactor")
  [ "$TARGET" = cortex-m4 ] && { [ -f "${rb%.rb}.regexp" ] || [ -f "${rb%.rb}.no_m4" ]; } && continue
  res=$work/res_val_$n
  val_res+=("$res")
  n=$((n + 1))
  wait_slot
  run_value "$rb" "$res" &
  running=$((running + 1))
done

nr=0
rterr_res=()
for rb in "$dir"/rterr/*.rb; do
  base=${rb##*/}; base=rterr_${base%.rb}
  [ -n "${MRBBC_LOWER_ONLY:-}" ] && case $base in $MRBBC_LOWER_ONLY) ;; *) continue ;; esac
  case $base in thread_ractor_*) case " $RT_CFLAGS " in *MRBBC_THREADS=1*) ;; *) continue ;; esac ;; esac  # (worker threads: mrbrt.c, "ThreadRactor")
  [ "$TARGET" = cortex-m4 ] && { [ -f "${rb%.rb}.regexp" ] || [ -f "${rb%.rb}.no_m4" ]; } && continue
  res=$work/res_rterr_$nr
  rterr_res+=("$res")
  nr=$((nr + 1))
  wait_slot
  run_rterr "$rb" "$res" &
  running=$((running + 1))
done

ne=0
err_res=()
for rb in "$dir"/err/*.rb; do
  base=${rb##*/}; base=err_${base%.rb}
  [ -n "${MRBBC_LOWER_ONLY:-}" ] && case $base in $MRBBC_LOWER_ONLY) ;; *) continue ;; esac
  case $base in thread_ractor_*) case " $RT_CFLAGS " in *MRBBC_THREADS=1*) ;; *) continue ;; esac ;; esac  # (worker threads: mrbrt.c, "ThreadRactor")
  [ "$TARGET" = cortex-m4 ] && { [ -f "${rb%.rb}.regexp" ] || [ -f "${rb%.rb}.no_m4" ]; } && continue
  res=$work/res_err_$ne
  err_res+=("$res")
  ne=$((ne + 1))
  wait_slot
  run_err "$rb" "$res" &
  running=$((running + 1))
done
wait

for res in "${val_res[@]}" "${rterr_res[@]}" "${err_res[@]}"; do
  [ -f "$res" ] || { echo "FAIL: missing result $res"; fail=1; continue; }
  if [ "$(cat "$res")" != "OK" ]; then
    cat "$res"
    fail=1
  fi
done

# A call site branches only to the methods of its name: the IR of a class with n one-line methods that one method calls in
# turn grows linearly with n (about twice for twice the methods), not with n * n.
dispatch_ir() {
  local n=$1 rb=$work/dispatch$1.rb i
  { echo "class C"; for i in $(seq 1 "$n"); do echo "  def m$i(x) = x + $i"; done
    echo "  def all(x)"; for i in $(seq 1 "$n"); do echo "    x = m$i(x)"; done; echo "    x"; echo "  end"; echo "end"
    echo "C.new.all(0)"; } > "$rb"
  mrbc -o "$work/dispatch$n.rite" "$rb" > /dev/null 2>&1 && "$work/lower" --value="$VALUE" "$work/dispatch$n.rite" | wc -c
}
small=$(dispatch_ir 60) big=$(dispatch_ir 120)
if [ -z "$small" ] || [ -z "$big" ] || [ "$small" -eq 0 ] || [ $((big * 10 / small)) -gt 25 ]; then
  echo "FAIL dispatch size: the IR of 60 methods is [$small] bytes, of 120 [$big] bytes (more than 2.5 times)"
  fail=1
fi

# --sym-ids: the name calls take indexes into the symbol table (no name's address), the most used names first and each run
# in name order (@a before @b here), and mrb_irep_0 hands the table over first: the names as one blob, an offset per index,
# the count, and pack_names' split and its bytes past 64 KiB (the ROM symbols). A class's layout is
# the indexes of its names (mrbbc_ivl_static_k); with --ivar-slot-hints a method's own ivar names its slot there too
# (mrbbc_getiv_s: @b is slot 1). Where the layout proves the slot, the read is mrbbc_getiv_f of it. MRBBC_LOWER_FLAGS="--no-ic --sym-ids" runs the programs in that form.
printf 'class C\n  def initialize; @a = :x; @b = 1; end\n  def f; @b + @b + @b; end\nend\nC.new.f\n' > "$work/symids.rb"
if mrbc -o "$work/symids.rite" "$work/symids.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --sym-ids "$work/symids.rite" > "$work/symids.ir"; then
  if ! grep -q '&"mrbbc_getiv_\(i" %[0-9]* %[0-9]*\|f" %[0-9]* %[0-9]*\) (const int 1))' "$work/symids.ir" ||
    ! grep -q '&"mrbbc_ivl_static_k" %[0-9]* @"mrbbc_ivl0" (const long 2))' "$work/symids.ir" ||
    ! "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --sym-ids --ivar-slot-hints "$work/symids.rite" |
      grep -q '&"mrbbc_getiv_\(s" %[0-9]* %[0-9]* (const int 1)\|f" %[0-9]* %[0-9]*\) (const int 1))' ||
    ! grep -q '&"mrbbc_sym_i" %[0-9]* (const int [0-9]*))' "$work/symids.ir" ||
    grep -q '&"mrbbc_\(getiv\|setiv\|sym\)" ' "$work/symids.ir" ||
    ! sed -n '/^(function "mrb_irep_0"/,/^  (eval/p' "$work/symids.ir" | tail -n 1 |
      grep -qx '  (eval (call void &"mrbbc_symtab_init_blob" @"mrbbc_symblob" @"mrbbc_symoffs" (const long [1-9][0-9]*) (const long [1-9][0-9]*) (const long 0)))' ||
    grep -q 'mrbbc_symtab_sorted' "$work/symids.ir"; then
    echo "FAIL sym ids: the IR of --sym-ids is not in its form"
    fail=1
  fi
else
  echo "FAIL sym ids: the lowering of --sym-ids failed"
  fail=1
fi

# --ivar-slot-hints: an attribute accessor of a class reads and writes its slot in the class's layout (mrbbc_getiv_s,
# mrbbc_setiv_s with the slot last); without the flag the accessors take the name lookup (ivar_attr_slots.rb)
if mrbc -o "$work/attr.rite" "$dir/ivar_attr_slots.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --sym-ids --ivar-slot-hints "$work/attr.rite" > "$work/attr.ir" &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --sym-ids --no-ivar-slot-hints "$work/attr.rite" > "$work/attr_plain.ir" &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --sym-ids --ivar-slot-hints --no-accessor-slot-hints "$work/attr.rite" > "$work/attr_noacc.ir"; then
  if ! grep -q '^  (eval (call void &"mrbbc_getiv_[sf]" %0 %1 ' "$work/attr.ir" ||
    ! grep -q '^  (eval (call void &"mrbbc_setiv_[sf]" %1 ' "$work/attr.ir" ||
    grep -q '&"mrbbc_\(getiv\|setiv\)_[sf]"' "$work/attr_plain.ir" ||
    grep -q '^  (eval (call void &"mrbbc_getiv_[sf]" %0 %1 ' "$work/attr_noacc.ir"; then
    echo "FAIL attr slots: the accessors of --ivar-slot-hints are not in their slot form"
    fail=1
  fi
else
  echo "FAIL attr slots: the lowering of ivar_attr_slots.rb failed"
  fail=1
fi

# IVAR_MODULE (--ivar-slot-hints): a module's methods and accessors read and write their instance variables at a slot every
# receiver's layout has the name at (mrbbc_getiv_s, mrbbc_setiv_s), so ivar_module_slots.rb has no dynamic ivar site. In
# ivar_module_slots_break.rb the class D includes the module without setting @tag, which only A and B set: the one read of
# @tag in the module's label keeps the name lookup (mrbbc_getiv_i), the other sites stay static.
ivar_dyn() { "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --sym-ids --ivar-slot-hints "$1" 2> /dev/null |
  grep -c '&"mrbbc_\(getiv\|setiv\)_i"'; }
if mrbc -o "$work/ivmod.rite" "$dir/ivar_module_slots.rb" > /dev/null 2>&1 &&
  mrbc -o "$work/ivmod_break.rite" "$dir/ivar_module_slots_break.rb" > /dev/null 2>&1; then
  static_dyn=$(ivar_dyn "$work/ivmod.rite") break_dyn=$(ivar_dyn "$work/ivmod_break.rite")
  static_s=$("$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --sym-ids --ivar-slot-hints "$work/ivmod.rite" 2> /dev/null |
    grep -c '&"mrbbc_\(getiv\|setiv\)_[sf]"')
  if [ "$static_dyn" != 0 ] || [ "$static_s" -lt 10 ] || [ "$break_dyn" != 1 ]; then
    echo "FAIL module slots: dynamic ivar sites [$static_dyn static, $break_dyn with a receiver that lacks the name], expected 0 and 1; static sites $static_s"
    fail=1
  fi
else
  echo "FAIL module slots: mrbc failed"
  fail=1
fi

if [ -f "$work/wide_blob.ir" ] && ! grep -q '&"mrbbc_symtab_init_blob" .*(const long [1-9][0-9]*)))' "$work/wide_blob.ir"; then
  echo "FAIL wide blob: the table's names do not pass 64 KiB"
  fail=1
fi

# --recv-guards-in: RECV_GUARD's class tests only in the listed methods and their blocks (a trailing /bK is ignored);
# the class words are one table (mrbbc_clsw), which the two CLASS instructions store and each guard reads
printf 'class H\n  def name = "h"\nend\nclass U\n  def self.s(l) = l.each { |x| x.name }\n  def a(l) = l.each { |x| x.name }\n  def b(l) = l.each { |x| x.name }\nend\nl = [H.new, 1]\nU.new.a(l); U.new.b(l); U.s(l)\n' > "$work/guards_in.rb"
printf '# hot\nU#a/b0\nU.s\n' > "$work/guards_in.txt"
guards() { "$work/lower" --value="$VALUE" --pointer="$POINTER" "$@" "$work/guards_in.rite" 2> /dev/null | grep -c '(offset @"mrbbc_clsw"'; }
if mrbc -o "$work/guards_in.rite" "$work/guards_in.rb" > /dev/null 2>&1; then
  all=$(guards) some=$(guards "--recv-guards-in=$work/guards_in.txt") none=$(guards --no-recv-guards)
  if [ "$all $some $none" != "5 4 2" ] ||
    "$work/lower" --value="$VALUE" --pointer="$POINTER" "$work/guards_in.rite" 2> /dev/null | grep -q '"mrbbc_clsw[0-9]'; then
    echo "FAIL recv guards in: guarded sites [$all $some $none], expected 5 4 2 uses of one table of class words"
    fail=1
  fi
else
  echo "FAIL recv guards in: mrbc failed"
  fail=1
fi

# PACKED_DIRECT: a Struct.packed member read in place under a test of the class word its site stored (mrbbc_pkcls): the one
# use of the table that stores the word, and one for each guarded send. A name another method of the program has takes no guard,
# and an undef_method or an alias_method takes them all away.
if [ "$VALUE" = 8 ] && [ "$POINTER" = 8 ]; then
  packed_uses() {
    mrbc -o "$work/packed_uses.rite" "$dir/$1.rb" > /dev/null 2>&1 || { echo mrbc; return; }
    shift
    "$work/lower" --value=8 --pointer=8 "$@" "$work/packed_uses.rite" 2> /dev/null | grep -c '(offset @"mrbbc_pkcls"'
  }
  got="$(packed_uses packed_direct_names) $(packed_uses packed_direct_names --no-recv-guards) $(packed_uses packed_direct_undef)"
  if [ "$got" != "2 1 1" ] || ! [ "$(packed_uses packed_direct)" -gt "$(packed_uses packed_direct --no-recv-guards)" ]; then
    echo "FAIL packed direct: uses of the packed classes' words [$got], expected 2 1 1, and more with guards in packed_direct"
    fail=1
  fi
  # PACKED_ELEM: array[i].member tests for the packed arrays' class and reads the record; not where the member has another method
  packed_elem_uses() {
    mrbc -o "$work/packed_elem.rite" "$1" > /dev/null 2>&1 || { echo mrbc; return; }
    "$work/lower" --value=8 --pointer=8 "$work/packed_elem.rite" 2> /dev/null | grep -c '@"mrbbc_rt_pkarr"'
  }
  printf 'P = Struct.packed(a: :u8, b: :u8)\nclass Q\n  def b = 1\nend\ndef f(x, i) = [x[i].a, x[i].b]\nf(P.array(1), 0)\n' > "$work/pe1.rb"
  printf 'P = Struct.packed(a: :u8, b: :u8)\nmodule Kernel\n  def [](i) = 1\nend\ndef f(x, i) = [x[i].a, x[i].b]\nf(P.array(1), 0)\n' > "$work/pe2.rb"
  got="$(packed_elem_uses "$work/pe1.rb") $(packed_elem_uses "$work/pe2.rb")"
  if [ "$got" != "1 0" ]; then
    echo "FAIL packed elem: reads of a record in place [$got], expected 1 0"
    fail=1
  fi
  # WORD_STORE: bytesplice of one packed Integer is a store, for the formats of 4 and 8 bytes; not in a size build, nor when the
  # program has a pack or a bytesplice of its own
  word_uses() { "$work/lower" --value=8 --pointer=8 "$@" "$work/word.rite" 2> /dev/null | grep -c '&"mrbbc_str_store"'; }
  cat > "$work/word.rb" << 'RUBY'
def put(s, i, v) = s.bytesplice(i, 4, [v].pack("V"))
def put8(s, i, v) = s.bytesplice(i, 8, [v].pack("Q<"))
def other(s, i, v) = s.bytesplice(i, 4, [v].pack("N"))
def two(s, i, v) = s.bytesplice(i, 4, [v, v].pack("vv"))
def looped(s)
  i = 0
  f = 0.5
  while i < 2
    s.bytesplice(i * 4, 4, [i].pack("V"))
    f = f * 1.5
    i += 1
  end
  f
end
looped("a".b * 8)
put("a".b * 4, 0, 1); put8("a".b * 8, 0, 1); other("a".b * 4, 0, 1); two("a".b * 4, 0, 1)
RUBY
  mrbc -o "$work/word.rite" "$work/word.rb" > /dev/null 2>&1
  got="$(word_uses) $(word_uses --compact)"
  for own in 'class Array; def pack(f) = "mine"; end' 'class String; alias bytesplice insert; end' 'String.define_method(:bytesplice) { |*a| a }'; do
    { echo "$own"; cat "$work/word.rb"; } > "$work/word2.rb"
    mrbc -o "$work/word.rite" "$work/word2.rb" > /dev/null 2>&1
    got="$got $(word_uses)"
  done
  if [ "$got" != "3 0 0 0 0" ]; then
    echo "FAIL word store: [$got], expected 3 0 0 0 0"
    fail=$((fail + 1))
  fi
  # WORD_LOAD: byteslice and unpack1 of one little-endian Integer is a read in place (--big-endian: byte by byte, the fourth
  # one shifted by 24), for the formats of 4 and 8 bytes; not in a size build, nor when the program has an unpack1 or a
  # byteslice of its own
  load_uses() { "$work/lower" --value=8 --pointer=8 --big-endian "$@" "$work/wload.rite" 2> /dev/null | grep -c 'wshl long %[0-9]* (const long 24)'; }
  cat > "$work/wload.rb" << 'RUBY'
def get(s, i) = s.byteslice(i, 4).unpack1("V")
def get8(s, i) = s.byteslice(i, 8).unpack1("q<")
def other(s, i) = s.byteslice(i, 4).unpack1("N")
def two(s, i) = s.byteslice(i, 4).unpack("V")
def kept(s, i)
  part = s.byteslice(i, 4)
  [part, part.unpack1("V")]
end
def looped(s)
  i = 0
  f = 0.5
  while i < 2
    f = f * 1.5 + s.byteslice(i * 4, 4).unpack1("l<")
    i += 1
  end
  f
end
looped("a".b * 8)
get("a".b * 4, 0); get8("a".b * 8, 0); other("a".b * 4, 0); two("a".b * 4, 0); kept("a".b * 4, 0)
RUBY
  mrbc -o "$work/wload.rite" "$work/wload.rb" > /dev/null 2>&1
  got="$(load_uses) $(load_uses --compact) $(load_uses --module=0,0)"
  for own in 'class String; def unpack1(f) = "mine"; end' 'class String; alias byteslice slice; end' 'String.define_method(:byteslice) { |*a| a }' \
    'module Kernel; def unpack1(f) = 1; end' '[:unpack1].each { |n| String.define_method(n) { |f| 1 } }'; do
    { echo "$own"; cat "$work/wload.rb"; } > "$work/wload2.rb"
    mrbc -o "$work/wload.rite" "$work/wload2.rb" > /dev/null 2>&1
    got="$got $(load_uses)"
  done
  if [ "$got" != "3 0 0 0 0 0 0 0" ]; then
    echo "FAIL word load: [$got], expected 3 0 0 0 0 0 0 0"
    fail=$((fail + 1))
  fi
  # String#setbyte writes in place (the test of the frozen and static bits, 34), not in a size build
  setbyte_uses() { "$work/lower" --value=8 --pointer=8 "$@" "$work/setbyte.rite" 2> /dev/null | grep -c '(const unsigned_char 34)'; }
  printf 'def put(s, i) = s.setbyte(i, 65)\nput("a" + "b", 0)\n' > "$work/setbyte.rb"
  mrbc -o "$work/setbyte.rite" "$work/setbyte.rb" > /dev/null 2>&1
  got="$(setbyte_uses) $(setbyte_uses --compact)"
  if [ "$got" != "1 0" ]; then
    echo "FAIL setbyte in place: [$got], expected 1 0"
    fail=1
  fi
fi

if mrbc -o "$work/direct_self.rite" "$dir/direct_self_definition.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --shared-dispatch \
    "$work/direct_self.rite" > "$work/direct_self.ir" &&
  awk '/^\(function / { body = ($2 ~ /^"mrb_k[0-9]+"/) }
       body && /call void &"mrb_m[0-9]+"/ { direct++ }
       body && /call int &"mrbbc_find_and_call_nb4?"/ { indirect++ }
       END { exit !(direct == 2 && indirect == 1) }' "$work/direct_self.ir"; then
  :
else
  echo "FAIL direct self definition: expected two direct calls and lookup after a call"
  fail=1
fi

# A call of a program method without keywords or a splat passes its registers (R[a] .. R[a+n]) as the argument vector:
# the receiver's operand is the vector's.
printf 'class C\n  def f(a, b) = a + b\nend\ndef g(c) = c.f(1, 2)\ng(C.new)\n' > "$work/argv_reg.rb"
if mrbc -o "$work/argv_reg.rite" "$work/argv_reg.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --shared-dispatch --no-direct-static-sends "$work/argv_reg.rite" > "$work/argv_reg.ir" &&
  awk '/call int &"mrbbc_find_and_call_nb4"/ { n++; same++; next } /call int &"mrbbc_find_and_call_nb"/ && / %[0-9]+ %[0-9]+ (@|\(const int)/ { n++; if (match($0, / %[0-9]+ %[0-9]+ (@|\(const int)/)) { split(substr($0, RSTART + 1, RLENGTH - 2), o, " "); if (o[1] == o[2]) same++ } }
       END { exit !(n >= 1 && same == n) }' "$work/argv_reg.ir"; then
  :
else
  echo "FAIL argv in registers: expected each send to pass its receiver's register as the argument vector"
  fail=1
fi

# A send of a name that is a program method and a builtin takes the pending exit from its result (NB_FOUND: -1 when no
# method is found, else the unwind flag), with no call of mrbbc_unwinding after it.
printf 'class C\n  def size = 1\nend\ndef f(x) = x.size\n[f(C.new), f([1, 2])]\n' > "$work/nb_found.rb"
if mrbc -o "$work/nb_found.rite" "$work/nb_found.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --shared-dispatch --no-recv-guards "$work/nb_found.rite" > "$work/nb_found.ir" &&
  awk '/^\(function / { body = ($2 ~ /^"mrb_m[0-9]+"/) }
       body && /call int &"mrbbc_find_and_call_nb4?" \(const long [0-9]+\)/ {
         m = $0; sub(/.*\(const long /, "", m); sub(/\).*/, "", m); if (int(m / 1024) % 2 == 1 && int(m / 4096) % 2 == 1) found++ }
       body && /call bool &"mrbbc_unwinding"/ { checks++ }
       END { exit !(found >= 1 && checks == 0) }' "$work/nb_found.ir"; then
  :
else
  echo "FAIL nb found: expected the send's result to carry the pending exit, with no mrbbc_unwinding call after it"
  fail=1
fi

# A self send whose name is one of two literals on every path binds each name's direct call (the
# static_names_branch program); the method with a parameter name keeps its lookup. --no-inline-calls: CALL_INLINE would
# lower the straight-line callees as their bodies, with no call left to count (also in the direct flag check below).
if mrbc -o "$work/static_names.rite" "$dir/static_names_branch.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --shared-dispatch --no-inline-calls \
    "$work/static_names.rite" > "$work/static_names.ir" &&
  awk '/^\(function / { fn = $2 }
       fn ~ /^"mrb_[mk][0-9]+"/ && /call void &"mrb_m[0-9]+"/ { direct[fn]++ }
       fn ~ /^"mrb_[mk][0-9]+"/ && /mrbbc_find_dyn/ { dyn[fn]++ }
       END {
         bound = 0; keep = 0; n = 0
         for (f in dyn) n++
         for (f in direct) if (direct[f] == 2 && !(f in dyn)) bound = 1
         for (f in dyn) if (!(f in direct)) keep = 1
         exit !(bound && keep && n == 1)
       }' "$work/static_names.ir"; then
  :
else
  echo "FAIL static names: expected the two-literal send bound to two direct calls and the parameter send to keep its lookup"
  fail=1
fi

# A method's stack frame that mrbbc_method_enter_bind binds follows its record in the slot "gcf": the prologue calls
# mrbbc_method_enter_bind4 with four arguments, and the function has no slot "frame".
printf 'def f(a, b = 2) = a + b\n[f(1), f(1, 3)]\n' > "$work/enter4.rb"
if mrbc -o "$work/enter4.rite" "$work/enter4.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" "$work/enter4.rite" > "$work/enter4.ir" &&
  awk '/^\(function / { body = ($2 ~ /^"mrb_m[0-9]+"/) }
       body && /call long &"mrbbc_method_enter_bind4" \$"gcf" %1 %[0-9]+ \(const long/ { four++ }
       body && /mrbbc_method_enter_bind"|\(slot "frame"/ { old++ }
       END { exit !(four >= 1 && old == 0) }' "$work/enter4.ir"; then
  :
else
  echo "FAIL enter bind4: expected the method's frame in its record's slot and a four-argument mrbbc_method_enter_bind4"
  fail=1
fi

# The size-bound form (--no-ic --sym-ids --no-rt-direct --no-enter-inline): one call enters and binds a block, one takes a
# pending return and leaves, an accessor is one call, and a Symbol goes with the [] or == it is loaded for. --int-inline-in keeps
# the inline integer path in the methods it names (hot) and out of the others (cold). (The last two at value 4: the wider
# layouts index an Array in place; cold gets Strings too, or TYPE_FLOW proves its operands small integers.)
printf '%s\n' 'class C' '  attr_accessor :a' '  def hot(x, y) = x + y' '  def cold(x, y) = x + y' \
  '  def find(h) = h.each { |k, v| return v if k == :b }' '  def get(h) = h.dup[:b]' 'end' \
  'c = C.new' 'c.a = 1' '[c.a, c.hot(1, 2), c.cold(1, 2), c.cold("a", "b"), c.find({ a: 1, b: 2 }), c.get({ b: 3 })]' > "$work/small.rb"
printf 'C#hot\n' > "$work/small.hot"
if mrbc -o "$work/small.rite" "$work/small.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --sym-ids --no-ivar-slot-hints --no-rt-direct --no-enter-inline --shared-dispatch \
    --no-inline-calls --no-flt-inline --int-inline-in="$work/small.hot" "$work/small.rite" > "$work/small.ir" &&
  awk -v value="$VALUE" '
       /^\(function "mrb_m/ { fn = $2; op[fn] = 0 }
       /^\(function "mrb_b/ { fn = "" }
       /mrbbc_block_enter_bind4/ { enter++ } /mrbbc_gc_leave_take/ { leave++ } /mrbbc_attr_get_i/ { get++ } /mrbbc_attr_set_i/ { set++ }
       /mrbbc_getidx_sym_i/ { idx++ } /mrbbc_eq_sym_i/ { eq++ }
       fn != "" && /\(wadd / { inline[fn]++ }
       END { n = 0; for (f in inline) n++
             exit !(enter && leave && get && set && eq && (value != 4 || (idx && n == 1))) }' "$work/small.ir"; then
  :
else
  echo "FAIL small methods: expected the one-call entry, exit, accessors and Symbol operands, and inline integers in C#hot only"
  fail=1
fi

# A method keeps its block in its frame only where something reads it from there: f copies nothing of %2, g's nested yield needs it.
printf 'def f(x) = x\ndef g(x) = [x].map { |i| yield(i) }\n[f(1), g(2) { |v| v }]\n' > "$work/blkcopy.rb"
if mrbc -o "$work/blkcopy.rite" "$work/blkcopy.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" $RC_COUNTS "$work/blkcopy.rite" > "$work/blkcopy.ir" &&
  awk -v rc="$RC_COUNTS" '/^\(function / { fn = $2; if (fn ~ /^"mrb_m[0-9]+"$/) reads[fn] = 0; next }
       fn ~ /^"mrb_m[0-9]+"$/ && /%2[ )]/ { reads[fn]++ }
       END { for (f in reads) { n++; if (reads[f]) r++ } exit !(rc != "" || (n == 2 && r == 1)) }' "$work/blkcopy.ir"; then
  :
else
  echo "FAIL block copy: expected only the method whose nested block yields to keep its block"
  fail=1
fi

# A method's function takes the count and the keyword flag in one word (argc << 2 | kw): its fourth and last parameter, and
# a direct call passes the two as one constant.
printf 'class C\n  def f(a, b = 2) = a + b\n  def g = f(1) + f(1, 3)\nend\nC.new.g\n' > "$work/argckw.rb"
if mrbc -o "$work/argckw.rite" "$work/argckw.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --shared-dispatch "$work/argckw.rite" > "$work/argckw.ir" &&
  awk '/^\(function "mrb_m[0-9]+"/ { fns++; if (index($0, "(param %5 \"argc_kw\" long))") && !index($0, "\"kw\"")) packed++ }
       /call void &"mrb_m[0-9]+" %[0-9]+ %[0-9]+ %[0-9]+ \(const long (4|9|8|12)\)\)/ { direct++ }
       /call void &"mrb_m[0-9]+" [^()]* \(const long [0-9]+\) \(const long [0-9]+\)\)/ { unpacked++ }
       END { exit !(fns >= 1 && packed == fns && direct >= 1 && unpacked == 0) }' "$work/argckw.ir"; then
  :
else
  echo "FAIL argc kw: expected the methods to take argc << 2 | kw as one parameter and the calls to pass one word"
  fail=1
fi

# A method's function returns the unwind flag, and a direct call tests it: no call of mrbbc_unwinding follows one.
printf 'class C\n  def f(x) = x + 1\n  def g(x) = f(x) * 2\nend\nC.new.g(1)\n' > "$work/dflag.rb"
if mrbc -o "$work/dflag.rite" "$work/dflag.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --shared-dispatch --no-rt-direct --no-inline-calls "$work/dflag.rite" > "$work/dflag.ir" &&
  awk '/^\(function "mrb_m[0-9]+"/ { fns++; if (index($0, "(ret int)")) ints++; direct_fn = 0 }
       /^\(function / { body = ($2 ~ /^"mrb_m[0-9]+"/) }
       body && /call int &"mrb_m[0-9]+"/ { direct++ }
       body && /call bool &"mrbbc_unwinding"/ { checks++ }
       END { exit !(fns >= 2 && ints == fns && direct >= 1 && checks == 0) }' "$work/dflag.ir"; then
  :
else
  echo "FAIL direct flag: expected the methods to return the unwind flag and the direct call to test it"
  fail=1
fi

# the lowerer's list of the names the runtime looks up
ruby "$root/scripts/mrbbc-runtime-names.rb" --check || fail=1

# --sym-ids: a def table's rows name their methods by symbol-table index (the info's two more bytes), with no table of
# name addresses (mrbbc_defn): the static run (DEF_ROM) has no names table.
printf 'class C\n  def a = 1\n  def b = 2\nend\nC.new.a + C.new.b\n' > "$work/defidx.rb"
if mrbc -o "$work/defidx.rite" "$work/defidx.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --sym-ids "$work/defidx.rite" > "$work/defidx.ir" &&
  ! grep -q '"mrbbc_defn"' "$work/defidx.ir" && grep -q '"mrbbc_drom[0-9]*" .* (scalar [0-9]* (ptr char) (null)) (addr [0-9]* (ptr char) @"mrbbc_defi"' "$work/defidx.ir"; then
  :
else
  echo "FAIL def index: expected the def rows to name their methods by symbol-table index under --sym-ids"
  fail=1
fi

# A native entry roots its body and dependencies and binds to the compiled method.
# shellcheck disable=SC2086
if mrbc -o "$work/entry.rite" "$dir/embed/entry_points.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --shared-dispatch --prune-uncalled $RC_COUNTS \
    '--entry-point=Game#frame/0' '--entry-point=Game#change_frame' "$work/entry.rite" > "$work/entry.ir" 2> "$work/entry.err" &&
  grep -q '1 method bodies of 1 names left out' "$work/entry.err" &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --shared-dispatch $RC_COUNTS \
    '--entry-point=Game#frame/0' '--entry-point=Game#change_frame' "$work/entry.rite" 2> "$work/entry-default.err" > /dev/null &&
  grep -q '1 method bodies of 1 names left out' "$work/entry-default.err" &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --shared-dispatch --no-prune-uncalled $RC_COUNTS \
    '--entry-point=Game#frame/0' '--entry-point=Game#change_frame' "$work/entry.rite" 2> "$work/entry-keep.err" > /dev/null &&
  ! grep -q 'left out' "$work/entry-keep.err" &&
  awk '/^\(function / { entry = ($2 == "\"mrbbc_entry_Game_frame\"") }
       entry && /call int &"mrbbc_find_any"/ { lookup = 1 }
       entry && /call void &"mrb_m[0-9]+"/ { direct = 1 }
       END { exit !direct || lookup }' "$work/entry.ir" &&
  ! "$work/lower" '--entry-point=Game#missing' "$work/entry.rite" > /dev/null 2> "$work/entry-missing.err" &&
  grep -q 'missing entry point' "$work/entry-missing.err" &&
  ! "$work/lower" '--entry-point=Game#frame/1' "$work/entry.rite" > /dev/null 2> "$work/entry-arity.err" &&
  grep -q 'has 0 arguments' "$work/entry-arity.err"; then
  :
else
  echo "FAIL entry point: expected a rooted, lookup-free native call and rejection of a missing method"
  fail=1
fi

if [ "$BACKEND" = c ] && [ "$TARGET" = host ] && [ "$(uname -s)" = Linux ]; then
  # shellcheck disable=SC2086
  if ! c_emit "$work/entry.ir" > "$work/entry.c" ||
    ! $CC -std=c99 $C_CFLAGS -DMRBBC_VALUE="$VALUE" $RT_CFLAGS -I"$rt" -Wl,--wrap=mrbbc_find_any \
      -o "$work/static-entry" "$work/entry.c" "$dir/embed/static_entry.c" "$work/mrbrt.o" "$onig_lib" -lm $RT_LIBS ||
    ! "$work/static-entry"; then
    echo "FAIL static entry: expected the compiled body without lookup"
    fail=1
  fi
fi

# --flat-dispatch: mrbbc_user_yield tests its six blocks in one chain, with no halving branch (lt.s) left in it.
printf '[1].each { |x| x }\n' | sed 'p;p;p;p;p' > "$work/flat.rb"
if mrbc -o "$work/flat.rite" "$work/flat.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --flat-dispatch "$work/flat.rite" > "$work/flat.ir"; then
  if sed -n '/^(function "mrbbc_user_yield"/,/^  (return))$/p' "$work/flat.ir" | grep -q '(lt\.s'; then
    echo "FAIL flat dispatch: mrbbc_user_yield still splits its blocks"
    fail=1
  fi
else
  echo "FAIL flat dispatch: the lowering of --flat-dispatch failed"
  fail=1
fi

# --no-ic: a new of a class with a simple initializer has no per-site cell (mrbbc_sinitc) in static data, and no code tracks
# the instances that do not escape (mrbbc_esc_*, mrbbc_obj_dead); without it, the new has its cell and the tracking is there.
printf 'class P\n  def initialize(x, y)\n    @x = x\n    @y = y\n  end\n  def sum = @x + @y\nend\ndef f(n) = P.new(n, 2).sum\nf(1)\n' > "$work/sinit.rb"
if mrbc -o "$work/sinit.rite" "$work/sinit.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" "$work/sinit.rite" > "$work/sinit.ir" &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic "$work/sinit.rite" > "$work/sinit_noic.ir"; then
  if ! grep -q '"mrbbc_sinitc' "$work/sinit.ir" || ! grep -qE '"mrbbc_(esc_|obj_dead)' "$work/sinit.ir" ||
    grep -qE '"mrbbc_(sinitc|esc_|obj_dead)' "$work/sinit_noic.ir"; then
    echo "FAIL no-ic sinit: the simple new's cell and the escape tracking are expected without --no-ic and not with it"
    fail=1
  fi
else
  echo "FAIL no-ic sinit: the lowering failed"
  fail=1
fi

# CASE_LIT: the `when` of a Symbol literal is tested in place, with no call of === (mrbbc_regex_send), and one of a String
# literal asks mrbbc_case_str first. A program that defines === or == where such a literal's class could take it, --no-ic and
# --module keep the call (case_literal_*.rb run such programs).
if [ "$VALUE" != 16 ]; then
  printf 'def f(v)\n  case v\n  when :a then 1\n  when nil then 2\n  end\nend\nf(:a)\n' > "$work/caselit.rb"
  printf 'def f(v)\n  case v\n  when "a" then 1\n  end\nend\nf("a")\n' > "$work/caselit_str.rb"
  { printf 'class Own\n  def ==(o) = true\nend\n'; cat "$work/caselit.rb"; } > "$work/caselit_own.rb"
  { printf 'class Symbol\n  def ===(o) = true\nend\n'; cat "$work/caselit.rb"; } > "$work/caselit_sym.rb"
  { printf 'module Kernel\n  def ==(o) = true\nend\n'; cat "$work/caselit.rb"; } > "$work/caselit_mod.rb"
  { printf 'def ==(o) = true\n'; cat "$work/caselit.rb"; } > "$work/caselit_top.rb"
  caselit_ir() {  # NAME [flags]: the IR of caselit programs
    local name=$1
    shift
    mrbc -o "$work/$name.rite" "$work/$name.rb" > /dev/null 2>&1 &&
      "$work/lower" --value="$VALUE" --pointer="$POINTER" "$@" "$work/$name.rite" 2> /dev/null
  }
  for name in caselit caselit_own; do
    if ! caselit_ir $name > "$work/caselit.ir" || grep -q '&"mrbbc_regex_send' "$work/caselit.ir"; then
      echo "FAIL case literal: $name still calls ==="
      fail=1
    fi
  done
  if ! caselit_ir caselit_str | grep -q '&"mrbbc_case_str"'; then
    echo "FAIL case literal: a String literal is not tested in place"
    fail=1
  fi
  for form in "caselit_sym" "caselit_mod" caselit_top "caselit --no-ic" "caselit --module=100,100"; do
    # shellcheck disable=SC2086
    if ! caselit_ir $form | grep -q '&"mrbbc_regex_send'; then
      echo "FAIL case literal: $form does not call ==="
      fail=1
    fi
  done
  # CASE_GUARD: where only the runtime can tell (a def in a module), the test in place is there too, behind its flag
  for form in caselit "caselit_sym" "caselit_mod --no-case-guard" "caselit_mod --module=100,100" \
    "caselit_mod --no-ic"; do
    # shellcheck disable=SC2086
    if caselit_ir $form | grep -q 'mrbbc_rt_case_eq'; then
      echo "FAIL case literal: $form tests the flag of ==="
      fail=1
    fi
  done
  if ! caselit_ir caselit_mod | grep -q 'mrbbc_rt_case_eq'; then
    echo "FAIL case literal: a program with a module's == has no test in place"
    fail=1
  fi
fi

# ARY_INCLUDE: a literal array that is only asked include? is not made: its items are compared in place (mrbbc_vals_include),
# and a list of String literals is a packed table (mrbbc_strs_include) whose STRINGs make nothing. A program that gives
# Array an include? (a def in Array, in a module, at the top level or on a singleton, an alias, define_method) and --module
# keep the array and the call; a def in another class of the program does not (ary_include_*.rb run such programs).
printf 'def f(x) = %%w[a bb].include?(x)\ndef g(a, x) = [a, :b].include?(x.to_s)\nf("a") && g(1, 2)\n' > "$work/aryinc.rb"
{ printf 'class Bag\n  def include?(x) = (@x = x)\nend\n'; cat "$work/aryinc.rb"; } > "$work/aryinc_other.rb"
{ printf 'class Array\n  def include?(x) = true\nend\n'; cat "$work/aryinc.rb"; } > "$work/aryinc_own.rb"
{ printf 'module Enumerable\n  def include?(x) = true\nend\n'; cat "$work/aryinc.rb"; } > "$work/aryinc_mod.rb"
{ printf 'def include?(x) = true\n'; cat "$work/aryinc.rb"; } > "$work/aryinc_top.rb"
{ printf 'class Bag\n  def self.include?(x) = true\nend\n'; cat "$work/aryinc.rb"; } > "$work/aryinc_single.rb"
{ printf 'class Array\n  def has(x) = true\n  alias include? has\nend\n'; cat "$work/aryinc.rb"; } > "$work/aryinc_alias.rb"
{ printf 'class Array\n  define_method(:include?) { |x| true }\nend\n'; cat "$work/aryinc.rb"; } > "$work/aryinc_dm.rb"
aryinc_ir() {  # NAME [flags]: the IR of an aryinc program
  local name=$1
  shift
  mrbc -o "$work/$name.rite" "$work/$name.rb" > /dev/null 2>&1 &&
    "$work/lower" --value="$VALUE" --pointer="$POINTER" "$@" "$work/$name.rite" 2> /dev/null
}
for name in aryinc aryinc_other; do
  if ! aryinc_ir $name > "$work/aryinc.ir" || [ "$(grep -c '&"mrbbc_strs_include" ' "$work/aryinc.ir")" != 1 ] ||
    [ "$(grep -c '&"mrbbc_vals_include" ' "$work/aryinc.ir")" != 1 ] || grep -q '&"mrbbc_ary_lit" .* (const long 2)' "$work/aryinc.ir" ||
    grep -q '&"mrbbc_str_new" .* (const long 2)' "$work/aryinc.ir"; then
    echo "FAIL array include: $name still makes the array or its Strings"
    fail=1
  fi
done
for form in "aryinc_own" "aryinc_mod" aryinc_top aryinc_single "aryinc_alias" \
  "aryinc_dm" "aryinc --module=100,100"; do
  # shellcheck disable=SC2086
  if ! aryinc_ir $form > "$work/aryinc.ir" || grep -q '&"mrbbc_\(strs\|vals\)_include" ' "$work/aryinc.ir" ||
    [ "$(grep -c '&"mrbbc_ary_lit" .* (const long 2)' "$work/aryinc.ir")" != 2 ]; then
    echo "FAIL array include: $form does not make the array"
    fail=1
  fi
done

# VEC_LOOPS: a counted loop over Arrays that only computes on small integers, reads and stores at its counter has, before its
# header, chunks that compute with no test (the "va" loop) and then store (the "vb" loop); a reduction alone has no second
# loop, and a copy no first. Not a loop that reads another Array after a store (the two may be one), indexes by more than its counter and a constant, reads below a store of the same register (what an earlier iteration stored),
# compares in its body, calls, writes its bound or uses a reduction's value; not with --no-vec-loops, and not where an Array
# is not indexed in place (a value wider or narrower than a pointer) or the stores are counted. & | ^, << and >> (by a
# constant of at most 30) and size are sends:
# not in a module of the open world (--module, which lowers f twice). vec_loops*.rb run such loops on Arrays that break what
# the chunks assume. The bytes of a String (getbyte, setbyte, bytesize: sends too) are taken as an Array's items are; a
# byte stored from bytes alone needs no first loop. Not a byte read after a store, or a register that is both.
vec_count() {  # LABEL [flags]: how many loops of that label the IR of vecl.rb has
  local label=$1
  shift
  "$MRBC" -o "$work/vecl.rite" "$work/vecl.rb" > /dev/null 2>&1 || { echo "not compiled"; return; }
  # shellcheck disable=SC2086
  "$work/lower" --value="$VALUE" --pointer="$POINTER" $RC_COUNTS "$@" "$work/vecl.rite" 2> /dev/null > "$work/vecl.ir" || { echo "not lowered"; return; }
  grep -c "(label \"$label" "$work/vecl.ir"
}
vec_on=1
{ [ "$VALUE" != "$POINTER" ] || [ -n "$RC_COUNTS" ]; } && vec_on=0
vec_table() {  # TEMPLATE: each line of stdin is the counts of "va" and "vb" loops, flags, and the body the template takes
  local template=$1 want_a want_b flags body got_a got_b
  while IFS='|' read -r want_a want_b flags body; do
    # shellcheck disable=SC2059
    printf "$template" "$body" > "$work/vecl.rb"
    # (x: a byte stored from bytes alone needs no first loop where a word is 64 bits; a narrower word tests the tree)
    [ "$want_a" != x ] || { [ "$VALUE" = 8 ] && want_a=0 || want_a=1; }
    [ "$vec_on" = 1 ] || want_a=0 want_b=0
    # shellcheck disable=SC2086
    got_a=$(vec_count va $flags) got_b=$(vec_count vb $flags)
    if [ "$got_a" != "$want_a" ] || [ "$got_b" != "$want_b" ]; then
      echo "FAIL vec loops: '$body' ${flags:+with $flags }has $got_a and $got_b loops, not $want_a and $want_b"
      fail=1
    fi
  done
}
vec_table 'def f(a, b, c, n)\n  s = 0\n  i = 0\n  while i < n\n%b\n    i += 1\n  end\n  s\nend\nf([1], [2], [3], 1)\n' << 'VEC'
1|1||    c[i] = a[i] + b[i]
1|0||    s += a[i] - b[i]
0|1||    c[i] = a[i]
1|1||    c[i] = a[i] + 1\n    b[i] = c[i] - s
1|1||    c[i] = (a[i] & b[i]) * 3
1|0||    s ^= a[i] | a.size
0|0|--no-vec-loops|    c[i] = a[i] + b[i]
2|2|--module=100,100|    c[i] = a[i] + b[i]
0|0|--module=100,100|    c[i] = a[i] & b[i]
0|0||    c[i] = a[i] + 1\n    s += b[i]
0|1||    c[i] = a[i + 1]
1|1||    c[i] = a[i - 1] + a[i + 1]
0|1||    a[i] = a[i + 1]
1|1||    c[i + 1] = a[i] * 2
0|0||    a[i] = a[i - 1] + 1
0|0||    a[i + 1] = a[i]
0|0||    c[i] = a[n - i]
0|0||    c[i] = a[i * 2]
1|1||    c[i] = (a[i] + b[i]) >> 1
1|1||    c[i] = a[i] << 2
1|0||    s += (a[i] << 4) ^ (a[i] >> 3)
0|0||    c[i] = a[i] >> n
0|0||    c[i] = a[i] << 31
0|0||    c[i] = 1 << a[i]
0|0||    s = s << 1
0|0|--module=100,100|    c[i] = a[i] >> 1
0|0||    s += a[i] if a[i] < b[i]
0|0||    s += a[i].abs
0|0||    s += a[i]\n    n -= 1
0|0||    s = a[i] - s
0|0||    s = s * a[i]
1|0||    s += a.getbyte(i)
x|1||    c.setbyte(i, a.getbyte(i) + n)
1|1||    c.setbyte(i, b[i])
1|0||    s ^= a.getbyte(i) * 3
0|0|--module=100,100|    s += a.getbyte(i)
0|0||    c.setbyte(i, 1)\n    s += a.getbyte(i)
0|0||    s += a.getbyte(i) + a[i]
1|0||    s += a.getbyte(i + 1)
x|1||    c.setbyte(i, a.getbyte(i + 2) + 1)
0|0||    a.setbyte(i, a.getbyte(i - 1))
x|1||    c.setbyte(i, (a.getbyte(i) >> 4) | (a.getbyte(i) << 4))
VEC
# The block of an inline iterator (times, upto, each, each_with_index, each_index, map, sum, inject) whose body is such a loop's: the chunks
# come after mrbbc_it_begin, start at the slot's index and leave it for the iterator, which calls the block for the rest.
# each has the chunks of an Array's (the parameter is the item) and of a Range's (the counter) where both read as loops.
# map's items go into the slot's Array and sum's into its accumulator, which is inject's too (a sum of the block's first
# parameter); of a Range, where the counter is the parameter, too.
# A block in a block takes the locals of the frame two out (the creator's own upvars); not those three out.
# Not a block with a jump (a condition, break, next), a call, self, select, an inject that is no sum or a
# sum from a value.
# vec_loops_blocks*.rb run them with other receivers and with a times and an each_with_index of the program's.
vec_table 'def f(a, b, c, n)\n  s = 0\n%b\n  s\nend\nf([1], [2], [3], 1)\n' << 'VEC'
1|1||  n.times { |i| c[i] = a[i] + b[i] }
1|0||  a.each_with_index { |x, i| s += x * b[i] }
1|0||  a.each { |x| s += x }
1|1||  2.times { n.times { |i| c[i] = a[i] + b[i] } }
1|0||  2.times { a.each { |x| s += x } }
1|1||  2.times { |k| a.each_with_index { |x, i| c[i] = x + k } }
0|0||  2.times { 2.times { a.each { |x| s += x } } }
2|0||  a.each { |x| s += x & c.size }
1|1||  a.each { |x| s += x; c[x] = 1 }
1|1||  (0...n).each { |i| c[i] = a[i] + b[i] }
1|1||  a.each_index { |i| c[i] = a[i] >> 1 }
1|1||  1.upto(n) { |i| c[i] = a[i - 1] + 1 }
1|1||  a.each_with_index { |x, i| a[i] = x * 3 }
x|1||  n.times { |i| c.setbyte(i, a.getbyte(i) ^ 90) }
1|1||  c = a.map { |x| x * 2 + 1 }
0|1||  c = a.map { |x| x }
1|1||  c = (0...n).map { |i| a[i] + b[i] }
1|0||  s = a.sum { |x| x * x }
1|0||  s = (0...n).sum { |i| a[i] * b[i] }
1|1||  c = a.map { |x| s += x; x >> 1 }
0|0|--no-vec-loops|  n.times { |i| c[i] = a[i] + b[i] }
0|0||  n.times { |i| c[i] = a[i] + b[i] if i > 2 }
0|0||  n.times { |i| c[i] = a[i] + g(i) }
0|0||  n.times { |i| a[i + 1] = a[i] }
0|0||  a.each { |x| s = x - s }
0|0||  n.times { |i| [1].each { |y| c[i] = a[i] + y } }
0|0||  n.downto(1) { |i| c[i] = a[i] }
0|0||  c = a.map { |x| x > 2 ? x : 0 }
0|0||  c = a.select { |x| x }
0|0||  s = a.sum(1) { |x| x * x }
1|0||  s = a.inject(0) { |t, x| t + x }
1|0||  s = a.inject { |t, x| t ^ x }
1|0||  s = (0...n).inject(0) { |t, i| t + a[i] * b[i] }
0|0||  s = a.inject(0) { |t, x| x }
0|0||  s = a.inject(1) { |t, x| t * 3 + x }
VEC

# ARY_INCLUDE further away: the argument is an instance variable, a constant, a literal, a sum of Strings, or a call with a block.
# Not one worked out across a jump.
printf 'K = 1\nclass P\n  def initialize = @v = 1\n  def iv(a) = [a, 2].include?(@v)\nend\ndef k(a) = [a, 2].include?(K)\ndef l(a) = [a, 2].include?("x")\ndef s(x) = %%w[a bb].include?("b" + x)\ndef b(a, x) = [a, 2].include?(x.find { |y| y })\ndef j(a, x) = [a, 2].include?(x ? 1 : a)\nP.new.iv(1) && k(1) && l(1) && s("b") && b(1, [1]) && j(1, 1)\n' > "$work/aryincfar.rb"
{ printf 'class Array\n  def include?(x) = true\nend\n'; cat "$work/aryincfar.rb"; } > "$work/aryincfar_own.rb"
for form in "aryincfar:4 1" "aryincfar_own:0 0" "aryincfar --module=100,100:0 0"; do
  # shellcheck disable=SC2086
  if ! aryinc_ir ${form%%:*} > "$work/aryinc.ir" ||
    got="$(grep -c '&"mrbbc_vals_include" ' "$work/aryinc.ir") $(grep -c '&"mrbbc_strs_include" ' "$work/aryinc.ir")" &&
    [ "$got" != "${form#*:}" ]; then
    echo "FAIL array include: ${form%%:*} has $got further away, expected ${form#*:}"
    fail=1
  fi
done

# VER_HOIST: an unboxed loop body (VER_KERNEL) has a second copy, whose labels end in "h", when an index or a sum is made of
# the loop's counter, of registers the loop does not write and of constants, or is a range of constants; its tests are made
# once before the loop. Not when the bound or the counter is written elsewhere in the loop and nothing else is known, not
# with --no-ver-hoist or --no-ver-kernel, and not where no loop gets an unboxed body (a value that is no 8-byte word,
# counted stores). ver_hoist.rb runs such loops on Arrays, bounds and offsets that fail the tests.
hoist_on=1
{ [ "$VALUE" != 8 ] || [ "$POINTER" != 8 ] || [ -n "$RC_COUNTS" ]; } && hoist_on=0
while IFS='|' read -r want flags body; do
  printf 'def f(a, b, k, n)\n  s = 0\n  i = 0\n  while i < n\n%b\n    i += 1\n  end\n  s\nend\nf([1.5], [2], 0, 1)\n' "$body" > "$work/vecl.rb"
  [ "$hoist_on" = 1 ] || want=0
  # shellcheck disable=SC2086
  got=$(vec_count 'vk[0-9]*h"' $flags)
  [ "$got" = 0 ] || got=1
  if [ "$got" != "$want" ]; then
    echo "FAIL ver hoist: '$body' ${flags:+with $flags }has $got second copies of its unboxed body, not $want"
    fail=1
  fi
done << 'HOIST'
1||    s += (a[i] * 0.5).to_i + b[k]
0|--no-ver-hoist|    s += (a[i] * 0.5).to_i + b[k]
0|--no-ver-kernel|    s += (a[i] * 0.5).to_i + b[k]
1||    b[k + i] = (a[i * 3 + 1] * 0.5).to_i
0||    s += (a[i] * 0.5).to_i\n    n -= 1
0||    s += (a[i] * 0.5).to_i\n    i += 2
1||    s += (a[s & 3] * 0.5).to_i\n    n -= 1
0||    s += (a[s] * 0.5).to_i\n    n -= 1
HOIST

# ARY_OPERAND: a literal array that is only the right operand of == or !=, the index of a [], or the argument of key? or
# include? is tried where its items are (mrbbc_vals_eq, mrbbc_strs_eq, mrbbc_vals_key_aref, mrbbc_vals_key_p) and is made only
# after a try that does not answer: each literal has one try. A program that gives a core class the name (a def, define_method,
# an alias, a module's or a singleton's def) and --module keep the array of that name alone; a def in the program's own class
# does not (ary_operand*.rb run such programs).
printf 'def e(x, a) = x == [a, 1]\ndef s(x) = x == %%w[a b]\ndef n(x, a) = x != [a, 1]\ndef g(h, a) = h[[a, 1]]\ndef k(h, a) = h.key?([a, 1])\ndef i(h, a) = h.include?([a, 1])\ne(1, 2) && s(1) && n(1, 2) && g({}, 1) && k({}, 1) && i({}, 1)\n' > "$work/aryopnd.rb"
{ printf 'class Bag\n  def ==(o) = true\n  def !=(o) = o\n  def [](k) = k\n  def key?(k) = k\n  def include?(k) = k\nend\n'; cat "$work/aryopnd.rb"; } > "$work/aryopnd_other.rb"
{ printf 'class Array\n  def ==(o) = true\nend\n'; cat "$work/aryopnd.rb"; } > "$work/aryopnd_eq.rb"
{ printf 'class Hash\n  def [](k) = k\nend\n'; cat "$work/aryopnd.rb"; } > "$work/aryopnd_aref.rb"
{ printf 'class Hash\n  define_method(:key?) { |k| k }\nend\n'; cat "$work/aryopnd.rb"; } > "$work/aryopnd_dm.rb"
{ printf 'class Hash\n  def has(k) = k\n  alias include? has\nend\n'; cat "$work/aryopnd.rb"; } > "$work/aryopnd_alias.rb"
{ printf 'module Lookup\n  def key?(k) = k\nend\n'; cat "$work/aryopnd.rb"; } > "$work/aryopnd_mod.rb"
{ printf 'class Bag\n  def self.include?(k) = k\nend\n'; cat "$work/aryopnd.rb"; } > "$work/aryopnd_single.rb"
aryopnd_counts() {  # the tries of ==/!= of values, == of Strings, [], key?/include? in an IR
  local f
  for f in mrbbc_vals_eq mrbbc_strs_eq mrbbc_vals_key_aref mrbbc_vals_key_p; do grep -c "&\"$f\" " "$work/aryopnd.ir"; done | tr '\n' ' '
}
for form in "aryopnd:2 1 1 2 " "aryopnd_other:2 1 1 2 " "aryopnd_eq:0 0 1 2 " "aryopnd_aref:2 1 0 2 " "aryopnd_dm:2 1 1 1 " \
  "aryopnd_alias:2 1 1 1 " "aryopnd_mod:2 1 1 1 " "aryopnd_single:2 1 1 1 " "aryopnd --module=100,100:0 0 0 0 "; do
  # shellcheck disable=SC2086
  if ! aryinc_ir ${form%%:*} > "$work/aryopnd.ir" || [ "$(aryopnd_counts)" != "${form#*:}" ]; then
    echo "FAIL array operand: ${form%%:*} tries [$(aryopnd_counts)], expected [${form#*:}]"
    fail=1
  fi
done

# ARY_OPERAND of + and concat: the items are appended from their registers (mrbbc_vals_add, mrbbc_vals_concat), and an x of
# `x + [...]` keeps no unboxed Float (no mrbbc_flt_box for `v += [i]`).
printf 'def a(x)\n  x += [1, 2]\n  x\nend\ndef c(x) = x.concat([1, 2])\na([]) && c([])\n' > "$work/aryapp.rb"
{ printf 'class Bag\n  def +(o) = o\n  def concat(o) = o\nend\n'; cat "$work/aryapp.rb"; } > "$work/aryapp_other.rb"
{ printf 'class Array\n  def +(o) = o\nend\n'; cat "$work/aryapp.rb"; } > "$work/aryapp_plus.rb"
{ printf 'class Array\n  alias concat push\nend\n'; cat "$work/aryapp.rb"; } > "$work/aryapp_alias.rb"
for form in "aryapp:1 1" "aryapp_other:1 1" "aryapp_plus:0 1" "aryapp_alias:1 0" "aryapp --module=100,100:0 0"; do
  # shellcheck disable=SC2086
  if ! aryinc_ir ${form%%:*} > "$work/aryapp.ir" ||
    got="$(grep -c '&"mrbbc_vals_add" ' "$work/aryapp.ir") $(grep -c '&"mrbbc_vals_concat" ' "$work/aryapp.ir")" &&
    [ "$got" != "${form#*:}" ]; then
    echo "FAIL array append: ${form%%:*} tries [$got], expected [${form#*:}]"
    fail=1
  fi
done
if ! aryinc_ir aryapp > "$work/aryapp.ir" || grep -q '&"mrbbc_flt_box" ' "$work/aryapp.ir"; then
  echo "FAIL array append: x + [...] keeps an unboxed Float"
  fail=1
fi

# CHR_EQ: s[i] that is only compared with a literal, or asked for by include?, is tried as a byte (mrbbc_chr_at), once per
# s[i]. A program that gives a core class the operator, or [], and --module keep the String; a def in the program's own class
# does not turn the rule off (chr_eq*.rb run such programs). The value of an s[i] that is read otherwise is made.
# (--compact keeps the call that is counted here: otherwise the byte is read in place, below.)
printf 'def e(s, i) = s[i] == "a"\ndef n(s, i) = s[i] != "a"\ndef c(l, s, i) = l.include?(s[i])\ndef v(s, i)\n  x = s[i]\n  x == "a"\nend\ne("a", 0) && n("a", 0) && c("a", "a", 0) && v("a", 0)\n' > "$work/chreq.rb"
{ printf 'class Bag\n  def ==(o) = o\n  def !=(o) = o\n  def [](i) = i\n  def include?(x) = x\nend\n'; cat "$work/chreq.rb"; } > "$work/chreq_other.rb"
{ printf 'class String\n  def [](i) = i\nend\n'; cat "$work/chreq.rb"; } > "$work/chreq_aref.rb"
{ printf 'class String\n  def ==(o) = o\nend\n'; cat "$work/chreq.rb"; } > "$work/chreq_eq.rb"
{ printf 'class Object\n  define_method(:!=) { |o| o }\nend\n'; cat "$work/chreq.rb"; } > "$work/chreq_dm.rb"
{ printf 'class String\n  alias include? start_with?\nend\n'; cat "$work/chreq.rb"; } > "$work/chreq_alias.rb"
for form in "chreq:3" "chreq_other:3" "chreq_aref:0" "chreq_eq:1" "chreq_dm:2" "chreq_alias:2" "chreq --module=100,100:0"; do
  # shellcheck disable=SC2086
  if ! aryinc_ir ${form%%:*} --compact > "$work/chreq.ir" || [ "$(grep -c '&"mrbbc_chr_at" ' "$work/chreq.ir")" != "${form#*:}" ]; then
    echo "FAIL character compare: ${form%%:*} tries $(grep -c '&"mrbbc_chr_at" ' "$work/chreq.ir"), expected ${form#*:}"
    fail=1
  fi
done

# CHR_LOCAL: `c = s[i]` of a local is tried as a byte (with its encoding times 256) when some reader compares it with a character. Not when
# nothing does, a block reads it, the body has a rescue, a core class has a [] of the program's, or with --module; a == of the
# program's on String leaves the reader none (chr_local*.rb run such programs). The liveness of registers is known only
# for values of a pointer's size (flt_inline), so there is no such local with any other.
chrl_on=0
[ "$VALUE" = "$POINTER" ] && chrl_on=2
printf 'def o(s, i, l)\n  c = s[i]\n  l << c if c == "a"\n  l\nend\ndef w(s, i)\n  c = s[i]\n  case c\n  when "a" then 1\n  end\nend\ndef n(s, i)\n  c = s[i]\n  c.size\nend\ndef b(s, i)\n  c = s[i]\n  [1].map { c } if c == "a"\nend\ndef r(s, i)\n  c = s[i]\n  c == "a"\nrescue TypeError\n  c\nend\no("a", 0, []) && w("a", 0) && n("a", 0) && b("a", 0) && r("a", 0)\n' > "$work/chrl.rb"
{ printf 'class Bag\n  def ==(o) = o\n  def [](i) = i\nend\n'; cat "$work/chrl.rb"; } > "$work/chrl_other.rb"
{ printf 'class String\n  def [](i) = i\nend\n'; cat "$work/chrl.rb"; } > "$work/chrl_aref.rb"
{ printf 'class String\n  def ==(o) = o\n  def ===(o) = o\nend\n'; cat "$work/chrl.rb"; } > "$work/chrl_eq.rb"
for form in "chrl:$chrl_on" "chrl_other:$chrl_on" "chrl_aref:0" "chrl_eq:0" "chrl --module=100,100:0"; do
  # shellcheck disable=SC2086
  if ! aryinc_ir ${form%%:*} > "$work/chrl.ir" || [ "$(grep -c ' (const int 256)))$' "$work/chrl.ir")" != "${form#*:}" ]; then
    echo "FAIL character local: ${form%%:*} tries $(grep -c ' (const int 256)))$' "$work/chrl.ir"), expected ${form#*:}"
    fail=1
  fi
done

# JUMP_THREAD, CMP_DIRECT and INLINE_COND: a jump to a test of the same register goes where that test leads (fewer tests against
# false and nil), and a comparison that only a jump reads stores no true (cmp_direct.rb runs such programs). With --module too, as they
# assume nothing about the program. The 16-byte values have tags, and none of the three.
if [ "$VALUE" != 16 ]; then
  printf 'def lt(a, b)\n  return 1 if a < b\n  2\nend\ndef wh(a, b)\n  n = 0\n  while (a || b) && n < 3\n    n += 1\n  end\n  n\nend\ndef yes?(x)\n  return true if x == 7\n  false\nend\ndef ic(x)\n  return 1 if yes?(x)\n  2\nend\ndef ch(s, i)\n  return 1 if s[i] == "x"\n  2\nend\nlt(1, 2)\nwh(1, 2)\nic(1)\nch("x", 0)\n' > "$work/cond.rb"
  cond_count() {  # PATTERN [flags]: the lines of cond.rb's IR that have it
    local pattern=$1
    shift
    aryinc_ir cond "$@" > "$work/cond.ir" && [ -s "$work/cond.ir" ] && grep -cE -- "$pattern" "$work/cond.ir"
  }
  for mode in "" "--module=100,100"; do
    # shellcheck disable=SC2086
    trues="$(cond_count '\(store .*\(const [a-z_]+ 20\)\)' $mode) $(cond_count '\(store .*\(const [a-z_]+ 20\)\)' $mode --no-cmp-direct)"
    # shellcheck disable=SC2086
    tests="$(cond_count '\(const [a-z_]+ -5\)' $mode) $(cond_count '\(const [a-z_]+ -5\)' $mode --no-jump-thread)"
    if [ "${trues% *}" -ge "${trues#* }" ]; then
      echo "FAIL comparison before a jump ($mode): true is stored $trues times, with and without the rule"
      fail=1
    fi
    if [ "${tests% *}" -ge "${tests#* }" ]; then
      echo "FAIL jump to a jump ($mode): $tests tests, with and without the rule"
      fail=1
    fi
  done
fi

# KW_REBUILD: the Hash of the keywords that a body rebuilds after KEYEND is not built where nothing reads the keyword register
# (kw_names_cached.rb runs such bodies), and stays for a zsuper in the body or in a block of it (kw_rebuild_read.rb). With --module too: it reads only the body's own bytecode.
printf 'def plain(a: 1, b: 2) = a + b\ndef yields(a: 1) = yield(a)\nplain(a: 3) + yields { |v| v }\n' > "$work/kwreb.rb"
printf 'class P\n  def f(**o) = o\n  def g(**o) = o\nend\nclass C < P\n  def f(a: 2) = super\n  def g(a: 2) = [1].map { super }\nend\nC.new.f\n' > "$work/kwreb_read.rb"
for form in "kwreb:less" "kwreb --module=100,100:less" "kwreb_read:same"; do
  # shellcheck disable=SC2086
  with=$(aryinc_ir ${form%%:*} | grep -c 'mrbbc_hash_lit')
  # shellcheck disable=SC2086
  without=$(aryinc_ir ${form%%:*} --no-kw-rebuild-elide | grep -c 'mrbbc_hash_lit')
  case ${form#*:} in
    # (one is the caller's own: the literal keywords of `plain(a: 3)`)
    less) [ "$with" = 1 ] && [ "$without" -ge 3 ] || { echo "FAIL keyword rebuild (${form%%:*}): $with Hashes built, $without without the rule (the caller's one, and three or more, expected)"; fail=1; } ;;
    same) [ "$with" = "$without" ] && [ "$with" -ge 2 ] || { echo "FAIL keyword rebuild (${form%%:*}): $with Hashes built where the register is read, $without without the rule"; fail=1; } ;;
  esac
done

# FRAME_REUSE: a function whose frame is on the heap hands it back at its exit (frame_reuse_rounds.rb runs such functions
# with closures that keep the frame and without); a function with a frame on the stack does not, and --no-frame-reuse
# leaves the call out.
printf 'class K\n  def run = yield(1)\nend\ndef heap(k, n)\n  a = n\n  k.run { |x| x + a }\nend\ndef flat(n) = n + 1\nheap(K.new, 2) + flat(1)\n' > "$work/frreuse.rb"
with=$(aryinc_ir frreuse | grep -c 'mrbbc_frame_done')
without=$(aryinc_ir frreuse --no-frame-reuse | grep -c 'mrbbc_frame_done')
heaps=$(aryinc_ir frreuse | grep -c 'mrbbc_gc_enter_heap')
[ "$with" -ge 1 ] && [ "$with" -le "$heaps" ] && [ "$without" = 0 ] || { echo "FAIL frame reuse: $with exits hand a frame back for $heaps heap frames, $without with --no-frame-reuse (one or more, at most one a heap frame, and none, expected)"; fail=1; }

# (a 4-byte value of a 64-bit target holds no record address: pblk_prepare)
if [ "$VALUE" != 4 ] || [ "$POINTER" != 8 ]; then
# BLK_REC_DYN: a literal block of a compact send is a record that the runtime's send keeps or moves to the heap
# (blk_rec_dyn_rounds.rb runs one site against callees that yield, keep the block, pass it on and are method_missing): the
# site has no promotion of its own and the program has the table of the methods that only yield, one '1' for K#run here.
# Not with --no-blk-rec-dyn, and not without compact sends.
printf 'class K\n  def run(x) = yield(x)\nend\nclass H\n  def run(x, &b) = (@b = b; 0)\nend\ndef site(o, n)\n  a = n\n  o.run(n) { |x| x + a }\nend\nsite(K.new, 2) + site(H.new, 1)\n' > "$work/brdyn.rb"
for form in "--compact --sym-names:0:1" "--compact --sym-names --no-blk-rec-dyn:1:0" ":x:0"; do
  flags=${form%%:*}; rest=${form#*:}
  # shellcheck disable=SC2086
  ir=$(aryinc_ir brdyn $flags)
  promotes=$(printf '%s\n' "$ir" | grep -c 'mrbbc_blk_promote')
  table=$(printf '%s\n' "$ir" | grep -c 'data "mrbbc_yield_only".*"0*10*\\000"')
  [ "${rest%%:*}" = x ] || [ "$promotes" = "${rest%%:*}" ] || { echo "FAIL dynamic block records ($flags): $promotes promotions at the site, ${rest%%:*} expected"; fail=1; }
  [ "$table" = "${rest#*:}" ] || { echo "FAIL dynamic block records ($flags): $table tables of the methods that only yield with one such method, ${rest#*:} expected"; fail=1; }
done

# BLK_REC_WIDE: a site inside a block body makes a nested record, and a site in a body with a rescue makes its record in the
# region's function, with the block register made nil after the protect call (blk_rec_wide_rounds.rb runs such sites
# against callees that keep the block). Not with --no-blk-rec-wide, in module mode, or (the nested record) without
# compact sends.
printf 'class K\n  def run(x) = yield(x)\nend\ndef inner(o, n)\n  [n].each do |i|\n    a = i\n    o.run(n) { |x| x + a }\n  end\nend\ndef guarded(o, n)\n  a = n\n  begin\n    o.run(n) { |x| x + a }\n  rescue IOError\n    0\n  end\nend\ninner(K.new, 2).size + guarded(K.new, 1)\n' > "$work/brwide.rb"
for form in "--compact --sym-names:1:1:1" "--compact --sym-names --no-blk-rec-wide:0:0:0" "--compact --sym-names --module:0:0:0" ":0:1:1"; do
  flags=${form%%:*}; rest=${form#*:}
  # shellcheck disable=SC2086
  ir=$(aryinc_ir brwide $flags)
  nested=$(printf '%s\n' "$ir" | grep -c 'mrbbc_block_rec_nested')
  recs=$(printf '%s\n' "$ir" | grep -c '"mrbbc_block_rec"')
  drops=$(printf '%s\n' "$ir" | grep -c 'mrbbc_blk_rec_drop')
  [ "$nested:$recs:$drops" = "$rest" ] || { echo "FAIL wide block records ($flags): $nested nested records, $recs records in a body with a rescue and $drops registers dropped after a protect call (as nested:records:drops), $rest expected"; fail=1; }
done
fi

# (the 8-byte word layout of a 64-bit target only: kw_rec_on)
if [ "$VALUE" = 8 ] && [ "$POINTER" = 8 ]; then
# KW_REC: the literal keywords of a compact send are the pairs in the caller's registers (kw_rec_rounds.rb runs one site
# against callees that bind keywords, take `**rest`, take the Hash as an argument, are method_missing and are redefined):
# the site calls mrbbc_send_ic_kw and builds no Hash, and the main program gives the runtime the methods that only bind
# their keywords, K#f here and not H#f with its `**rest` (method numbers 1 and 2). Not with --no-kw-rec, and not without
# compact sends.
printf 'class K\n  def f(x, a:, b: 2) = x + a + b\nend\nclass H\n  def f(x, **o) = o.size\nend\ndef site(o, n)\n  o.f(n, a: 1, b: n)\nend\nsite(K.new, 2) + site(H.new, 1)\n' > "$work/kwrec.rb"
for form in "--compact --sym-names:1:0:1" "--compact --sym-names --no-kw-rec:0:1:0" ":0:1:0"; do
  flags=${form%%:*}; rest=${form#*:}
  # shellcheck disable=SC2086
  ir=$(aryinc_ir kwrec $flags)
  sends=$(printf '%s\n' "$ir" | grep -c '&"mrbbc_send_ic_kw"')
  hashes=$(printf '%s\n' "$ir" | grep -c '&"mrbbc_hash_new"\|&"mrbbc_hash_lit" .* (const long 2)')
  table=$(printf '%s\n' "$ir" | grep -c 'data "mrbbc_kw_direct_names".*"1:1:a,b;\\000"')
  [ "$sends:$hashes:$table" = "$rest" ] || { echo "FAIL keyword records ($flags): $sends sends of the pairs, $hashes Hashes built at the site and $table tables of K#f alone, $rest expected"; fail=1; }
done
fi

# CHR_SET: include? of a constant that is always one frozen literal is a bit test. Not for a literal that is not frozen, a
# constant with two values or one set on one side of a jump, a program with a const_set, a core include? of the program's, or
# with --module (chr_set*.rb run such programs). The byte of s[i] is read with no call.
printf '# frozen_string_literal: true\nWS = " \\t"\ndef ws(s, i) = WS.include?(s[i])\ndef lc(s, i)\n  c = s[i]\n  c == "a" || WS.include?(c)\nend\nws("a", 0) || lc("a", 0)\n' > "$work/chrset.rb"
{ printf '# frozen_string_literal: true\nmodule M\n  WS = "x"\nend\n'; sed 1d "$work/chrset.rb"; } > "$work/chrset_two.rb"
sed 1d "$work/chrset.rb" > "$work/chrset_thawed.rb"
sed 's/^WS = .*/WS = "abc".size > 2 ? "a" : "b"/' "$work/chrset.rb" > "$work/chrset_pick.rb"
{ cat "$work/chrset.rb"; printf 'Object.const_set(:WS, "x")\n'; } > "$work/chrset_set.rb"
{ printf '# frozen_string_literal: true\nclass String\n  def include?(o) = o\nend\n'; sed 1d "$work/chrset.rb"; } > "$work/chrset_own.rb"
# (with no character locals, chrl_on, the c of lc is made: one site less, and with no byte loads in place that site calls)
chrset_on="0 0" chrset_off="2 0"
[ "$VALUE" != 16 ] && [ "$VALUE" != "$POINTER" ] && chrset_on="0 1" chrset_off="1 1"
for form in "chrset:$chrset_on" "chrset_two:$chrset_off" "chrset_thawed:$chrset_off" "chrset_pick:$chrset_off" "chrset_set:$chrset_off" "chrset_own:0 0" "chrset --module=100,100:0 0"; do
  # shellcheck disable=SC2086
  if ! aryinc_ir ${form%%:*} > "$work/chrset.ir" ||
    got="$(grep -c '&"mrbbc_chr_include" ' "$work/chrset.ir") $(grep -c '&"mrbbc_chr_\(enc_\)\?at0\?" ' "$work/chrset.ir")" &&
    [ "$got" != "${form#*:}" ]; then
    echo "FAIL character set: ${form%%:*} has [$got], expected [${form#*:}]"
    fail=1
  fi
done

# STR_ROOM: the String that an interpolation or a sum appends to is made with room, a guess that needs no closed world (so
# --module has it too): past a jump in a piece, but not for a literal that is stored, compared or appended to by <<.
printf 'def i(x) = "a#{x}b"\ndef j(x) = "#{x ? 1 : 2}!"\ndef s(x) = "<" + x + ">"\ndef k(x)\n  t = "k"\n  t << x\n  t\nend\ndef e(x) = x == "e"\ni(1) + j(2) + s("c") + k("d") + e("f").to_s\n' > "$work/room.rb"
for form in "room:3" "room --module=100,100:3"; do
  # shellcheck disable=SC2086
  if ! aryinc_ir ${form%%:*} > "$work/room.ir" || [ "$(grep -c '&"mrbbc_str_new_room" ' "$work/room.ir")" != "${form#*:}" ]; then
    echo "FAIL room for the pieces: ${form%%:*} has $(grep -c '&"mrbbc_str_new_room" ' "$work/room.ir"), expected ${form#*:}"
    fail=1
  fi
done

# JOIN_OWN and STR_ARG: a join that is only appended to a new String appends its pieces, and a literal that is only the argument
# of a core method is the site's one String. Not a join that is kept or whose left operand is another value, not a literal that a
# method not known to drop it takes, not when a core class has a method of the name, nor with --module.
printf 'def i(x) = "<#{x.join(",")}>"\ndef a(x) = "<" + x.join + ">"\ndef k(x)\n  j = x.join\n  "<" + j\nend\ndef o(y, x) = y + x.join\ndef s(y) = y.start_with?("a")\ndef m(y) = y.concat("a")\ni([1]) + a([1]) + k([1]) + o("a", [1]) + s("a").to_s + m("".dup)\n' > "$work/jown.rb"
{ printf 'class Bag\n  def join(s) = s\n  def start_with?(s) = s\nend\n'; cat "$work/jown.rb"; } > "$work/jown_other.rb"
{ printf 'class Array\n  def join(s = 1) = "own"\nend\n'; cat "$work/jown.rb"; } > "$work/jown_join.rb"
{ printf 'class String\n  alias start_with? <<\nend\n'; cat "$work/jown.rb"; } > "$work/jown_sw.rb"
for form in "jown:2 2" "jown_other:2 2" "jown_join:0 1" "jown_sw:2 1" "jown --module=100,100:0 0"; do
  # shellcheck disable=SC2086
  if ! aryinc_ir ${form%%:*} > "$work/jown.ir" ||
    got="$(grep -c '&"mrbbc_join_own" ' "$work/jown.ir") $(grep -c '&"mrbbc_str_new_arg" ' "$work/jown.ir")" &&
    [ "$got" != "${form#*:}" ]; then
    echo "FAIL join and literal arguments: ${form%%:*} has [$got], expected [${form#*:}]"
    fail=1
  fi
done

# ARG_USE: a String literal that a method of the program only reads (itself or through another), and the receiver of String#b, is
# the site's frozen String (mrbbc_str_new_frozen_ic), not a new one (mrbbc_str_new). One that the method keeps, gives back or
# changes, or that a block of it names, is new; so are all when a define_method, an alias or a method_missing may take the call,
# when String has a method of the program's that the reader calls, and with --module (arg_use*.rb run such programs).
printf 'def r(x) = "<#{x}>"\ndef r2(x) = r(x)\ndef k(x) = @a = x\ndef g(x) = x\ndef c(x) = x << "y"\ndef bl(x) = [1].map { x }\ndef go = [r("a"), r2("b"), "c".b, k("d"), g("e"), c("f"), bl("g")]\ngo\n' > "$work/argu.rb"
{ printf 'class Bag\n  define_method(:r) { |x| x << "z" }\nend\n'; cat "$work/argu.rb"; } > "$work/argu_dm.rb"
{ printf 'class Bag\n  def z(x) = x << "z"\n  alias r2 z\nend\n'; cat "$work/argu.rb"; } > "$work/argu_alias.rb"
{ printf 'class Bag\n  def r(x) = x << "z"\nend\n'; cat "$work/argu.rb"; } > "$work/argu_def.rb"
{ printf 'class Bag\n  def method_missing(n, *a) = a[0] << "z"\nend\n'; cat "$work/argu.rb"; } > "$work/argu_mm.rb"
{ printf 'class String\n  def b = self << "z"\n  def to_s = self\nend\n'; cat "$work/argu.rb"; } > "$work/argu_str.rb"
for form in "argu:3" "argu_dm:1" "argu_alias:2" "argu_def:1" "argu_mm:1" "argu_str:0" "argu --module=100,100:0"; do
  # shellcheck disable=SC2086
  if ! aryinc_ir ${form%%:*} > "$work/argu.ir" || [ "$(grep -c '&"mrbbc_str_new_frozen\(_ic\)\?" ' "$work/argu.ir")" != "${form#*:}" ]; then
    echo "FAIL argument use: ${form%%:*} shares $(grep -c '&"mrbbc_str_new_frozen\(_ic\)\?" ' "$work/argu.ir"), expected ${form#*:}"
    fail=1
  fi
done

# OWN_SUM, PIECE and JOIN_OWN over jumps (RegFlow): a sum whose left operand is a new String on every path appends to it, and a
# literal or a join that is one arm of the operand of an append is appended there. Not a left operand that some path takes from
# elsewhere, not when a core class has the operator, nor with --module, but for the literal arms of an interpolation, which
# calls no method. STR_ARG takes the first literal of split(sep, limit) and of start_with? of two too (flow_append*.rb).
printf 'def t(x) = "[" + (x ? x : "n") + "]"\ndef o(x) = (x ? x : "n") + "]"\ndef l(x) = (x ? "a" : "b") + x.to_s\ndef a(s, x) = s << (x ? "a" : "b")\ndef i(x) = "#{x ? "a" : "b"}"\ndef j(x) = "(#{x ? x.join : 1})"\ndef s(x) = x.split(",", 2)\ndef w(x) = x.start_with?("a", "b")\nt("a") + o(nil) + l(1) + a("".dup, 1) + i(1) + j([1]) + s("a")[0] + w("a").to_s\n' > "$work/flowap.rb"
{ printf 'class Bag\n  def +(o) = o\n  def <<(o) = o\n  def join = 1\n  def split(a, b) = a\nend\n'; cat "$work/flowap.rb"; } > "$work/flowap_other.rb"
{ printf 'class String\n  def <<(o) = o\n  def split(a, b) = [a]\nend\n'; cat "$work/flowap.rb"; } > "$work/flowap_own.rb"
{ printf 'class String\n  alias plus +\n  def +(o) = plus(o)\nend\n'; cat "$work/flowap.rb"; } > "$work/flowap_plus.rb"
for form in "flowap:2 4 1 3 2" "flowap_other:2 4 1 3 2" "flowap_own:2 2 1 3 1" "flowap_plus:0 2 1 3 2" "flowap --module=100,100:0 0 0 3 0"; do
  # shellcheck disable=SC2086
  aryinc_ir ${form%%:*} > "$work/flowap.ir" || fail=1
  got=
  for f in append_own append_lit join_own strcat_lit str_new_arg; do got="$got $(grep -c "&\"mrbbc_$f\" " "$work/flowap.ir")"; done
  if [ "$got" != " ${form#*:}" ]; then
    echo "FAIL appends over jumps: ${form%%:*} has$got, expected ${form#*:}"
    fail=1
  fi
done

# RANGE_INDEX: s[a..b] is tried without its Range (mrbbc_slice_at); a def or alias of [] in a core class and --module keep the
# Range, and so does a Range that a local holds (range_index*.rb run such programs).
printf 'def i(s, a, b) = s[a..b]\ndef e(s, a) = s[a...-1]\ndef v(s, a)\n  r = a..2\n  s[r]\nend\ni("abc", 0, 1) + e("abc", 0) + v("abc", 0)\n' > "$work/rngix.rb"
{ printf 'class Bag\n  def [](i) = i\nend\n'; cat "$work/rngix.rb"; } > "$work/rngix_other.rb"
{ printf 'class Array\n  def [](i) = i\nend\n'; cat "$work/rngix.rb"; } > "$work/rngix_def.rb"
{ printf 'class String\n  alias [] index\nend\n'; cat "$work/rngix.rb"; } > "$work/rngix_alias.rb"
for form in "rngix:2" "rngix_other:2" "rngix_def:0" "rngix_alias:0" "rngix --module=100,100:0"; do
  # shellcheck disable=SC2086
  if ! aryinc_ir ${form%%:*} > "$work/rngix.ir" || [ "$(grep -c '&"mrbbc_slice_at" ' "$work/rngix.ir")" != "${form#*:}" ]; then
    echo "FAIL range index: ${form%%:*} tries $(grep -c '&"mrbbc_slice_at" ' "$work/rngix.ir"), expected ${form#*:}"
    fail=1
  fi
done

# PIECE: a literal or an Integer#chr that is only appended or added is tried without its String. A def or alias of the operator
# (or of chr) in a core class and --module keep the String; the literal of an interpolation calls no method, so nothing does.
printf 'def l(o) = o << "lit"\ndef c(o, i) = o << i.chr\ndef a(o) = o + "lit"\ndef s(x) = "a#{x}lit"\nl("".dup) + c("".dup, 65) + a("q") + s(1)\n' > "$work/piece.rb"
{ printf 'class Bag\n  def <<(o) = o\n  def +(o) = o\n  def chr = 1\nend\n'; cat "$work/piece.rb"; } > "$work/piece_other.rb"
{ printf 'class String\n  def <<(o) = o\nend\n'; cat "$work/piece.rb"; } > "$work/piece_app.rb"
{ printf 'class Integer\n  alias chr to_s\nend\n'; cat "$work/piece.rb"; } > "$work/piece_chr.rb"
{ printf 'class String\n  define_method(:+) { |o| o }\nend\n'; cat "$work/piece.rb"; } > "$work/piece_add.rb"
for form in "piece:1 1 1 1" "piece_other:1 1 1 1" "piece_app:0 0 1 1" "piece_chr:1 0 1 1" "piece_add:1 1 0 1" "piece --module=100,100:0 0 0 1"; do
  # shellcheck disable=SC2086
  aryinc_ir ${form%%:*} > "$work/piece.ir" || fail=1
  got=
  for f in append_lit append_chr add_lit strcat_lit; do got="$got $(grep -c "&\"mrbbc_$f\" " "$work/piece.ir")"; done
  if [ "$got" != " ${form#*:}" ]; then
    echo "FAIL piece: ${form%%:*} has$got, expected ${form#*:}"
    fail=1
  fi
done

# OWN_SUM: the sums of a literal append to it. Over a jump too (RegFlow). Not the first sum of another value, and not when a core class
# may have a + of the program's, nor with --module.
printf 'def par(x) = "(" + x + ")"\ndef three(x) = "#{x}:" + x + "," + x\ndef first(x, y) = x + y + x\ndef jump(x) = "[" + (x ? x : "n") + "]"\npar("a") + three("b") + first("c", "d") + jump("e")\n' > "$work/own_sum.rb"
{ printf 'class Bag\n  def +(o) = o\nend\n'; cat "$work/own_sum.rb"; } > "$work/own_sum_other.rb"
{ printf 'class String\n  alias plus +\n  def +(o) = plus(o)\nend\n'; cat "$work/own_sum.rb"; } > "$work/own_sum_own.rb"
for form in "own_sum:4 4 0" "own_sum_other:4 4 0" "own_sum_own:0 0 0" "own_sum --module=100,100:0 0 0"; do
  # shellcheck disable=SC2086
  aryinc_ir ${form%%:*} > "$work/own_sum.ir" || fail=1
  got=
  for f in append_own append_lit add_lit; do got="$got $(grep -c "&\"mrbbc_$f\" " "$work/own_sum.ir")"; done
  if [ "$got" != " ${form#*:}" ]; then
    echo "FAIL own_sum: ${form%%:*} has$got, expected ${form#*:}"
    fail=1
  fi
done

# OWN_SUM of arrays: the sums of a literal array append to it (mrbbc_append_own, and mrbbc_vals_concat for a literal on the
# right). Over a jump too. Not the first sum of another value (mrbbc_vals_add), not one that was stored first, and not when a
# core class may have a + of the program's, nor with --module.
printf 'def both(a, x, b) = [a] + x + [b]\ndef blk(x) = [0] + x.map { |y| y }\ndef first(x) = x + [1] + x\ndef jump(x) = [0] + (x ? x : [1])\ndef kept(x)\n  s = [0]\n  s + x\nend\nboth(1, [2], 3) + blk([1]) + first([1]) + jump([2]) + kept([3])\n' > "$work/own_ary.rb"
{ printf 'class Bag\n  def +(o) = o\nend\n'; cat "$work/own_ary.rb"; } > "$work/own_ary_other.rb"
{ printf 'class Array\n  alias plus +\n  def +(o) = plus(o)\nend\n'; cat "$work/own_ary.rb"; } > "$work/own_ary_own.rb"
for form in "own_ary:3 1 1" "own_ary_other:3 1 1" "own_ary_own:0 0 0" "own_ary --module=100,100:0 0 0"; do
  # shellcheck disable=SC2086
  aryinc_ir ${form%%:*} > "$work/own_ary.ir" || fail=1
  got=
  for f in append_own vals_concat vals_add; do got="$got $(grep -c "&\"mrbbc_$f\" " "$work/own_ary.ir")"; done
  if [ "$got" != " ${form#*:}" ]; then
    echo "FAIL own_sum of arrays: ${form%%:*} has$got, expected ${form#*:}"
    fail=1
  fi
done

# ISA_INLINE (class_test): x.is_a?(C) and C === x are in place for a core class, reopened or not, and for a class that stands apart
# from the core ones, a Struct.new's and one read as A::B included. They stay the runtime's for a subclass of a core class, a name
# also assigned, a superclass that is another expression, a Struct.new whose block breaks or that is one of two choices, a Struct
# of the program's own, a program that sets that constant (or one of a computed name) by name, --module and --no-isa-inline (isa_program_class.rb and class_test*.rb
# run such programs).
if [ "$VALUE" = "$POINTER" ] && [ "$VALUE" != 16 ]; then
  isa_prog() { printf '%s\ndef t(x) = x.is_a?(Node)\nt(1)\n' "$2" > "$work/$1.rb"; }
  isa_prog isacls 'class Node; end'
  isa_prog isacls_err 'class Base < StandardError; end
class Node < Base; end'
  isa_prog isacls_sub 'class Base < String; end
class Node < Base; end'
  isa_prog isacls_assigned 'Node = String'
  isa_prog isacls_expr 'class Node < Class.new(String); end'
  isa_prog isacls_struct 'Node = Struct.new(:a, :b)'
  isa_prog isacls_ssup 'class Node < Struct.new(:a, :b); end'
  isa_prog isacls_sbreak 'Node = Struct.new(:a) { break String }'
  isa_prog isacls_schoice 'Node = $x ? String : Struct.new(:a)'
  isa_prog isacls_sown 'class Struct; end
module M
  class Struct
    def self.new(*a) = String
  end
  Node = Struct.new(:a)
  def self.t(x) = x.is_a?(Node)
end
class Node < String; end
M.t(1)'
  isa_prog isacls_cset 'class Node; end
Object.const_set(:Other, 1)'
  isa_prog isacls_csetown 'class Node; end
Object.const_set(:Node, 1)'
  isa_prog isacls_csetdyn 'class Node; end
Object.const_set(["Oth", "er"].join, 1)'
  printf 'module M\n  class Node; end\nend\ndef t(x) = x.is_a?(M::Node)\nt(1)\n' > "$work/isacls_path.rb"
  printf 'class Node; end\ndef t(x)\n  case x\n  when Node then 1\n  end\nend\nt(1)\n' > "$work/isacls_when.rb"
  printf 'class Node < String; end\ndef t(x)\n  case x\n  when Node then 1\n  end\nend\nt(1)\n' > "$work/isacls_whensub.rb"
  printf 'class Integer\n  def two = 2\nend\ndef t(x) = x.is_a?(Integer)\nt(1)\n' > "$work/isacls_core.rb"
  for form in "isacls:1" "isacls_err:1" "isacls_sub:0" "isacls_assigned:0" "isacls_expr:0" "isacls_cset:1" "isacls_csetown:0" "isacls_csetdyn:0" "isacls_cset --no-const-narrow:0" "isacls_core:1" \
    "isacls_struct:1" "isacls_ssup:1" "isacls_sbreak:0" "isacls_schoice:0" "isacls_sown:0" "isacls_path:1" \
    "isacls --module=100,100:0" "isacls --no-isa-inline:0"; do
    # the inline test jumps to a label after the runtime's call and its unwind check
    # shellcheck disable=SC2086
    aryinc_ir ${form%%:*} > "$work/isacls.ir" || fail=1
    got=$(awk '/&"mrbbc_reflect(_u)?"/ { at = NR } /\(label "ok/ && at && NR - at <= 3 { n++ } END { print n + 0 }' "$work/isacls.ir")
    if [ "$got" != "${form#*:}" ] || ! grep -q '&"mrbbc_reflect' "$work/isacls.ir"; then
      echo "FAIL program class test: ${form%%:*} has $got in place, expected ${form#*:}"
      fail=1
    fi
  done
  # FLONUM: a lowered program calls the runtime's function of its own value of FLONUM (a runtime of the other does not
  # link), and a Float is decoded in place (a rotate of the word) unless --no-flonum
  printf 'def t(x) = x * 2.5\nt(1.5)\n' > "$work/isflonum.rb"
  # the 4-byte layout has no FLONUM (and no such call), and its Symbol word keeps two low bits
  isflonum_forms=("isflonum:mrbbc_abi_flonum:1" "isflonum --no-flonum:mrbbc_abi_boxed_flt:0")
  symbol_mask=7
  if [ "$VALUE" != 8 ]; then
    isflonum_forms=()
    symbol_mask=3
  fi
  for form in "${isflonum_forms[@]}"; do
    # shellcheck disable=SC2086
    aryinc_ir ${form%%:*} > "$work/flonum.ir" || fail=1
    rest=${form#*:}
    decodes=$(grep -c '(bitcast double ' "$work/flonum.ir")
    if ! grep -q "&\"${rest%:*}\"" "$work/flonum.ir" || [ "$((decodes > 0))" != "${rest#*:}" ]; then
      echo "FAIL flonum IR: ${form%%:*} ($decodes decodes)"
      fail=1
    fi
  done
  # a Symbol is of Symbol alone: x.is_a?(Symbol) is in place and tests the word's low bits (three with FLONUM) against 2, which a test of
  # another class does too (a Symbol is of none of them); not in a program that sets Symbol (or a computed name) by name, with --module or with
  # --no-isa-inline (isa_inline_symbol.rb and isa_inline_symbol_shadow.rb run such programs)
  printf 'def t(x) = x.is_a?(Symbol)\nt(1)\n' > "$work/isasym.rb"
  printf 'def t(x) = x.is_a?(Symbol)\nt(1)\nObject.const_set(:Other, 1)\n' > "$work/isasym_cset.rb"
  printf 'def t(x) = x.is_a?(Symbol)\nt(1)\nObject.const_set(:Symbol, 1)\n' > "$work/isasym_csetown.rb"
  for form in "isasym:1" "isacls:1" "isasym_cset:1" "isasym_csetown:0" "isasym_cset --no-const-narrow:0" "isasym --module=100,100:0" "isasym --no-isa-inline:0"; do
    # shellcheck disable=SC2086
    aryinc_ir ${form%%:*} > "$work/isacls.ir" || fail=1
    got=$(awk '/&"mrbbc_reflect(_u)?"/ { at = NR } /\(label "ok/ && at && NR - at <= 3 { n++ } END { print n + 0 }' "$work/isacls.ir")
    syms=$(awk -v m="$symbol_mask" '$0 ~ ("\\(and [a-z_ ]+ %[a-z0-9_.]+ \\(const [a-z_ ]+ " m "\\)\\)") { at = NR } /bool \(eq [a-z_ ]+ %[a-z0-9_.]+ \(const [a-z_ ]+ 2\)\)/ && at && NR - at == 1 { n++ } END { print n + 0 }' "$work/isacls.ir")
    if [ "$got" != "${form#*:}" ] || [ "$syms" != "${form#*:}" ]; then
      echo "FAIL Symbol class test: ${form%%:*} has $got in place with $syms test(s) of a Symbol's word, expected ${form#*:}"
      fail=1
    fi
  done
  # a `when Node` in place tests the kind byte of a program object (5), which nothing else in these programs does
  for form in "isacls_when:1" "isacls_whensub:0" "isacls_when --module=100,100:0" "isacls_when --no-isa-inline:0"; do
    # shellcheck disable=SC2086
    aryinc_ir ${form%%:*} > "$work/isacls.ir" || fail=1
    got=$(grep -c 'bool (eq unsigned_char .*(const unsigned_char 5)' "$work/isacls.ir")
    if [ "$got" != "${form#*:}" ] || ! grep -q '&"mrbbc_regex_send' "$work/isacls.ir"; then
      echo "FAIL program class case: ${form%%:*} has $got in place, expected ${form#*:}"
      fail=1
    fi
  done
fi

# --prune-uncalled leaves out the functions of the pruned bodies and their blocks (prune_uncalled: the 8 bodies and the
# blocks of unused_helper and top_dead); --prune-uncalled=strict prunes nothing where a send's name is computed.
# shellcheck disable=SC2086
prune_fns() {
  mrbc -o "$work/prune_$1.rite" "$2" > /dev/null 2>&1 &&
    "$work/lower" --value="$VALUE" $3 "$work/prune_$1.rite" 2> "$work/prune_$1.err" | grep '^(function "mrb_[mb][0-9]' | grep -vc '^(function "mrb_m[0-9]*_fe"'  # (not FAST_ENTRY's functions)
}
# ROW_DISPATCH and ROW_ENTRY: row_entry.rb's sites are guarded direct calls with entries of their callees, and plain sends
# under --no-row-dispatch (the programs' output is checked with the other programs).
if [ "$VALUE" = 8 ] && { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ row_entry == $MRBBC_LOWER_ONLY ]]; }; then
  mrbc -o "$work/row_check.rite" "$dir/row_entry.rb" > /dev/null 2>&1
  "$work/lower" --value="$VALUE" --pointer="$POINTER" "$work/row_check.rite" > "$work/row_check.ir" 2> /dev/null
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-row-dispatch "$work/row_check.rite" > "$work/row_off.ir" 2> /dev/null
  if grep -q mrbbc_row_items "$work/row_check.ir" && grep -q '^(function.*_t1000"' "$work/row_check.ir" &&
     [ -s "$work/row_off.ir" ] && ! grep -q mrbbc_row_items "$work/row_off.ir"; then :; else
    echo "FAIL row_dispatch: the sites are not guarded direct calls, or --no-row-dispatch left one"
    fail=1
  fi
fi
# The dispatchers by a number are jump tables with the default backend (scripts/pathb-qbe-emit.rb, Fn#dispatch_run: the IL's
# jtab). tests/mrbbc/lower/dispatch_table.ir has three dispatches that are tables (a tree of halves, 64-bit numbers
# with a hole and a negative start, arms that store) and four that must stay comparisons (a test that is read again, numbers
# far apart, a number its half of the tree never reaches, under eight arms); its main returns 0 where each gives what the
# comparisons give. And a program of eight methods or more has a table in mrbbc_user_call_kw.
if [ "$BACKEND" = qbe ] && [ "$VALUE" = 8 ] && [ "$TARGET" = host ] && { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ dispatch_table == $MRBBC_LOWER_ONLY ]]; }; then
  dt=$root/tests/mrbbc/lower/dispatch_table.ir
  if qbe_emit "$dt" > "$work/dispatch_table.ssa" 2> "$work/dispatch_table.err" &&
    [ "$(grep -c '^	jtab ' "$work/dispatch_table.ssa")" = 3 ] &&
    "$CODEGEN" "$work/dispatch_table.ssa" > "$work/dispatch_table.s" 2>> "$work/dispatch_table.err" &&
    cc -o "$work/dispatch_table" "$work/dispatch_table.s" && "$work/dispatch_table"; then
    :
  else
    echo "FAIL dispatch table: expected three jump tables in dispatch_table.ir and its main to return 0 ($(head -c 200 "$work/dispatch_table.err"))"
    fail=1
  fi
  if mrbc -o "$work/dt_fe.rite" "$dir/fast_entry.rb" > /dev/null 2>&1 &&
    "$work/lower" --value="$VALUE" "$work/dt_fe.rite" 2> /dev/null > "$work/dt_fe.ir" &&
    qbe_emit "$work/dt_fe.ir" 2> /dev/null | awk '/^(export )?function .*\$mrbbc_user_call_kw\(/ { f = 1 } f && /^\tjtab / { n++ } /^}/ { f = 0 } END { exit n != 1 }'; then
    :
  else
    echo "FAIL dispatch table: expected a jump table in fast_entry.rb's mrbbc_user_call_kw"
    fail=1
  fi
fi

# The QBE emitter's cdiv and crem (scripts/pathb-qbe-emit.rb's r_divrem): divrem_guard.ir's functions give C's result for
# every pair of edge values, and abort for a zero divisor and for the most negative value by -1.
if [ "$BACKEND" = qbe ] && [ "$VALUE" = 8 ] && [ "$TARGET" = host ] && { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ divrem_guard == $MRBBC_LOWER_ONLY ]]; }; then
  if qbe_emit "$dir/divrem_guard.ir" > "$work/divrem.ssa" 2> "$work/divrem.err" &&
    "$CODEGEN" "$work/divrem.ssa" > "$work/divrem.s" 2>> "$work/divrem.err" &&
    cc -O1 -o "$work/divrem" "$dir/divrem_guard_main.c" "$work/divrem.s" 2>> "$work/divrem.err" && "$work/divrem" > "$work/divrem.out"; then
    :
  else
    echo "FAIL divrem guard: $(head -c 300 "$work/divrem.err" "$work/divrem.out" 2> /dev/null)"
    fail=1
  fi
fi

# FRAME_DEAD: frame_dead.rb's functions say that their frame is their own and where its registers die; --no-frame-dead says
# neither, and a function with a rescue (a catch table: with_rescue) says neither in any case.
if [ "$VALUE" = 8 ] && [ "$TARGET" = host ] && { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ frame_dead == $MRBBC_LOWER_ONLY ]]; }; then
  mrbc -o "$work/fd_frame_dead.rite" "$dir/frame_dead.rb" > /dev/null 2>&1
  fd_count() { "$work/lower" --value="$VALUE" ${2:-} "$work/fd_frame_dead.rite" 2> /dev/null | grep -c "$1"; }
  own=$(fd_count '^  (own "frame")$')
  dead=$(fd_count '^  (dead %[0-9]* 8 4)$')
  off=$(fd_count '^  (own \|^  (dead ' --no-frame-dead)
  # (the functions with a rescue, which call mrbbc_rescue_match)
  resc=$("$work/lower" --value="$VALUE" "$work/fd_frame_dead.rite" 2> /dev/null |
    awk '/^\(function / { if (t) bad += n; n = 0; t = 0 } /^  \(own |^  \(dead / { n++ } /mrbbc_rescue_match/ { t = 1; r++ } END { if (t) bad += n; print r ? bad + 0 : "no rescue" }')
  if [ "$own" -lt 6 ] || [ "$dead" -lt 20 ] || [ "$off" != 0 ] || [ "$resc" != 0 ]; then
    echo "FAIL frame_dead: $own functions with (own \"frame\") (6 or more expected), $dead (dead ...) statements (20 or more expected), $off of either with --no-frame-dead (0 expected), $resc of either in functions with a rescue (0 expected)"
    fail=1
  fi
fi

# SLOW_RARE: in slow_rare.rb the runtime's call of an operator with an inline way starts a rarely run block ((unlikely) right
# before it); the call of == does not, and --no-slow-rare says it before none.
if [ "$VALUE" != 16 ] && { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ slow_rare == $MRBBC_LOWER_ONLY ]]; }; then
  mrbc -o "$work/sr_slow_rare.rite" "$dir/slow_rare.rb" > /dev/null 2>&1
  # (the calls of mrbbc_binop_at behind an (unlikely): all, and those of == and !=, which are operators 8 and 9)
  sr_count() {
    "$work/lower" --value="$VALUE" --pointer="$POINTER" ${1:-} "$work/sr_slow_rare.rite" 2> /dev/null |
      awk 'p ~ /^ *\(unlikely\)$/ && /"mrbbc_binop_at"/ { n++; if ($0 ~ /\(const int [89]\)/) e++ } /"mrbbc_binop_at" \(const int 8\)/ { q++ } { p = $0 } END { print n + 0, e + 0, q + 0 }'
  }
  read -r rare rare_eq eqs <<< "$(sr_count)"
  read -r off _ _ <<< "$(sr_count --no-slow-rare)"
  if [ "$rare" -lt 20 ] || [ "$rare_eq" != 0 ] || [ "$eqs" -lt 2 ] || [ "$off" != 0 ]; then
    echo "FAIL slow_rare: $rare calls of mrbbc_binop_at behind (unlikely) (20 or more expected), $rare_eq of them of == or != (0 expected) among $eqs calls of == (2 or more expected), $off with --no-slow-rare (0 expected)"
    fail=1
  fi
fi

# ACCESSOR_CELL: with --thread-state the inlined sites of one accessor share a cell, so thread_ractor_accessor_cell.rb has
# far fewer cells of instance variables than sites; --no-accessor-cell, and a lowering without --thread-state, give each site
# its own.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ thread_ractor_accessor_cell == $MRBBC_LOWER_ONLY ]]; then
  mrbc -o "$work/ac_cells.rite" "$dir/thread_ractor_accessor_cell.rb" > /dev/null 2>&1
  ac_count() { "$work/lower" --value="$VALUE" --pointer="$POINTER" "$@" "$work/ac_cells.rite" 2> /dev/null | grep -c '^(global "mrbbc_ivic'; }
  ac_shared=$(ac_count --thread-state); ac_own=$(ac_count --thread-state --no-accessor-cell); ac_plain=$(ac_count)
  if [ "$ac_own" -lt 100 ] || [ $((3 * ac_shared)) -gt "$ac_own" ] || [ "$ac_plain" != "$ac_own" ]; then
    echo "FAIL accessor_cell: $ac_shared cells with --thread-state (a third or less of the sites' expected), $ac_own with --no-accessor-cell (100 or more expected), $ac_plain without --thread-state (as many expected)"
    fail=1
  fi
fi

# FAST_ENTRY: fast_entry.rb's small methods start with the fast code (a label "feN" each); --no-fast-entry has none.
# fast_entry_open_ops.rb, which defines & and |, has it for the methods without them only; fast_entry_calls.rb has functions of
# fast code that other fast code calls (mrb_mN_fe); fast_entry_writes.rb's methods that write have an undo log; and in
# fast_entry_direct.rb a body's own code has a small method's fast code at the call (fe_inline: a label "feNd" each) or calls
# its function (fe_wrap).
if [ "$VALUE" = 8 ] && [ "$TARGET" = host ] && { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ fast_entry == $MRBBC_LOWER_ONLY ]]; }; then
  fe_count() { "$work/lower" --value="$VALUE" ${3:-} "$work/$1.rite" 2> /dev/null | grep -c "$2"; }
  for name in fast_entry fast_entry_open_ops fast_entry_calls fast_entry_writes fast_entry_direct fast_entry_inline fast_entry_edges const_site; do
    mrbc -o "$work/fe_$name.rite" "$dir/$name.rb" > /dev/null 2>&1
  done
  on=$(fe_count fe_fast_entry '^  (label "fe[0-9]*")$')
  off=$(fe_count fe_fast_entry 'fe[0-9]*"\|mrbbc_fe_null' --no-fast-entry)
  ops=$(fe_count fe_fast_entry_open_ops '^  (label "fe[0-9]*")$')
  fns=$(fe_count fe_fast_entry_calls '^(function "mrb_m[0-9]*_fe"')
  logs=$(fe_count fe_fast_entry_writes '^  (slot "felog" ')
  direct=$(fe_count fe_fast_entry_direct 'call long &"mrb_m[0-9]*_fe"\|(label "fe[0-9]*d")')
  # fast_entry_inline.rb's step has the fast code of its four small methods in place, with no test of self again where the
  # caller's guard holds (a word compared with the caller's self); const_site.rb's reads have cells (CONST_SITE)
  inl=$(fe_count fe_fast_entry_inline '(label "fe[0-9]*d")')
  csites=$(fe_count fe_const_site 'call void &"mrbbc_getconst_lex_c' --no-const-final)
  if [ "$inl" -lt 4 ] || [ "$csites" -lt 4 ]; then
    echo "FAIL fast_entry: $inl call sites with fast code in place in fast_entry_inline (4 or more expected), $csites constant sites with a cell in const_site (4 or more expected)"
    fail=1
  fi
  # fast_entry_edges.rb: the results of fast code at a call go behind the call's test for an unwinding (a label "feNd" right
  # behind one), a run-time accessor's body is made at its calls, and IVAR_DIRECT's guard tests a family of several classes
  # with one unsigned comparison
  behind=$("$work/lower" --value="$VALUE" "$work/fe_fast_entry_edges.rite" 2> /dev/null | grep -A3 'mrbbc_rt_unwind_pending' | grep -c '(label "fe[0-9]*d")')
  dyn=$(fe_count fe_fast_entry_edges 'call void &"mrbbc_dyn_attr_call"')
  fam=$(fe_count fe_fast_entry_edges '(lt.u int (const int [0-9]*) %')
  if [ "$behind" -lt 4 ] || [ "$dyn" -lt 10 ] || [ "$fam" -lt 4 ]; then
    echo "FAIL fast_entry: in fast_entry_edges $behind results of fast code behind the test for an unwinding (4 or more expected), $dyn calls of a run-time accessor's body (10 or more expected), $fam family guards of one comparison (4 or more expected)"
    fail=1
  fi
  if [ "$on" -lt 13 ] || [ "$off" != 0 ] || [ "$ops" != 5 ] || [ "$fns" -lt 3 ] || [ "$logs" -lt 10 ] || [ "$direct" -lt 4 ]; then
    echo "FAIL fast_entry: $on methods with the fast code (13 or more expected), $off lines of it with --no-fast-entry (0 expected), $ops in fast_entry_open_ops (5 expected), $fns functions in fast_entry_calls (3 or more expected), $logs undo logs in fast_entry_writes (10 or more expected), $direct calls of fast code in fast_entry_direct (4 or more expected)"
    fail=1
  fi
fi
# IVAR_DIRECT's guard object: ivar_guard_object.rb's bodies take the object their sites read from the guard (the runtime's
# poison object where it fails) and test no flag at a site; --no-rt-direct and --no-ivar-direct have no such object. A
# variable a Float operator reads sets a pair of the site's own (no read of mrbbc_rt_fret_given behind a slot's read),
# and a write of a register that may hold a double stores an Integer in the slot (the Float's call, then the slot's test).
if [ "$VALUE" = 8 ] && [ "$TARGET" = host ] && { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ ivar_guard_object == $MRBBC_LOWER_ONLY ]]; }; then
  mrbc -o "$work/igo.rite" "$dir/ivar_guard_object.rb" > /dev/null 2>&1
  igo() { "$work/lower" --value="$VALUE" --sym-names ${2:-} "$work/igo.rite" 2> /dev/null | grep -c "$1"; }
  poison=$(igo 'load (ptr unsigned_char) @"mrbbc_rt_iv_poison"')
  nort=$(igo 'mrbbc_rt_iv_poison' --no-rt-direct)
  noiv=$(igo 'mrbbc_rt_iv_poison' --no-ivar-direct)
  fltset=$("$work/lower" --value="$VALUE" --sym-names "$work/igo.rite" 2> /dev/null | grep -A1 'call void &"mrbbc_setiv_flt"' | grep -c '^  (let %[0-9]* (ptr long) (offset %[0-9]* [0-9]*))$')
  if [ "$poison" -lt 5 ] || [ "$nort" != 0 ] || [ "$noiv" != 0 ] || [ "$fltset" -lt 1 ]; then
    echo "FAIL ivar guard object: $poison bodies with the poison object (5 or more expected), $nort lines of it with --no-rt-direct and $noiv with --no-ivar-direct (0 expected), $fltset writes of a possible double with the slot's store (1 or more expected)"
    fail=1
  fi
fi
# FE_GATE: fast_entry_gate.rb's step, a body without a loop, reads the word of its sites' budgets once (a load of
# mrbbc_fegN) and its sites keep their bits in it (the stores); --no-fast-entry has no word. Its jumps on a slot's word
# test the truth first (the mask -13), its body's own reads of a slot test the word less 8, and a comparison before its
# jump sets the branch's register to a constant on each way.
if [ "$VALUE" = 8 ] && [ "$TARGET" = host ] && { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ fast_entry_gate == $MRBBC_LOWER_ONLY ]]; }; then
  mrbc -o "$work/feg.rite" "$dir/fast_entry_gate.rb" > /dev/null 2>&1
  feg() { "$work/lower" --value="$VALUE" --sym-names ${2:-} "$work/feg.rite" 2> /dev/null | grep -c "$1"; }
  words=$(feg '(load long @"mrbbc_feg')
  bits=$(feg '(store long @"mrbbc_feg')
  off=$(feg 'mrbbc_feg' --no-fast-entry)
  truth=$(feg '(const long -13))')
  less=$(feg 'wsub long %[0-9]* (const long 8))')
  arms=$(feg '(const bool [01])) (goto "ok')
  if [ "$words" -lt 4 ] || [ "$bits" -lt 6 ] || [ "$off" != 0 ] || [ "$truth" -lt 2 ] || [ "$less" -lt 4 ] || [ "$arms" -lt 12 ]; then
    echo "FAIL fast entry gate: $words reads of a body's word (4 or more expected), $bits stores of a site's bit (6 or more expected), $off lines of it with --no-fast-entry (0 expected), $truth jumps on a slot's truth first (2 or more expected), $less reads of a slot with the one test (4 or more expected), $arms ways of a comparison with the jump's constant (12 or more expected)"
    fail=1
  fi
fi
# FE_SELF_SITE: fe_self_site.rb's fast code in place at a call on self reads no class's family number (a load at 68 of
# the class) where the body's guard has tested the object; --no-fe-self-site has the tests at every site.
# ATTR_SELF_SITE: attr_self_site.rb's calls on self of a reader's name have a cell of ATTR_SITE each; --no-attr-self-site
# leaves the cells of the sends with a receiver.
if [ "$VALUE" = 8 ] && [ "$TARGET" = host ] && { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ fe_self_site == $MRBBC_LOWER_ONLY ]]; }; then
  mrbc -o "$work/fess.rite" "$dir/fe_self_site.rb" > /dev/null 2>&1
  mrbc -o "$work/atss.rite" "$dir/attr_self_site.rb" > /dev/null 2>&1
  fess() { "$work/lower" --value="$VALUE" --sym-names ${2:-} "$work/$3.rite" 2> /dev/null | grep -c "$1"; }
  fam_on=$(fess '(ptr int) (offset %[0-9]* 68))' "" fess)
  fam_off=$(fess '(ptr int) (offset %[0-9]* 68))' --no-fe-self-site fess)
  cells_on=$(fess '^(global "mrbbc_attrsite' "" atss)
  cells_off=$(fess '^(global "mrbbc_attrsite' --no-attr-self-site atss)
  if [ "$fam_on" -lt 1 ] || [ $((fam_off - fam_on)) -lt 4 ] || [ "$cells_off" -lt 1 ] || [ $((cells_on - cells_off)) -lt 10 ]; then
    echo "FAIL self sites: $fam_on reads of a class's family number in fe_self_site, $fam_off with --no-fe-self-site (4 or more above expected); $cells_on ATTR_SITE cells in attr_self_site, $cells_off with --no-attr-self-site (10 or more below expected)"
    fail=1
  fi
fi
# ATTR_CLEAR: attr_clear.rb's ATTR_SITE cells learn through mrbbc_attr_site_learn_clear, and their code has no test of the
# method epoch; --no-attr-clear and --thread-state have the test and the plain learning call. The runtime moves the method
# epoch nowhere but in METH_EPOCH_BUMP, which clears the cells.
if [ "$VALUE" = 8 ] && [ "$TARGET" = host ] && { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ attr_clear == $MRBBC_LOWER_ONLY ]]; }; then
  mrbc -o "$work/atcl.rite" "$dir/attr_clear.rb" > /dev/null 2>&1
  atcl() { "$work/lower" --value="$VALUE" --sym-names ${2:-} "$work/atcl.rite" 2> /dev/null | grep -c "$1"; }
  clear_on=$(atcl '&"mrbbc_attr_site_learn_clear"') plain_on=$(atcl '&"mrbbc_attr_site_learn"')
  clear_off=$(atcl '&"mrbbc_attr_site_learn_clear"' --no-attr-clear) plain_off=$(atcl '&"mrbbc_attr_site_learn"' --no-attr-clear)
  clear_thr=$(atcl '&"mrbbc_attr_site_learn_clear"' --thread-state)
  epoch_on=$(atcl '(load long @"mrbbc_rt_meth_epoch")') epoch_off=$(atcl '(load long @"mrbbc_rt_meth_epoch")' --no-attr-clear)
  bumps=$(grep -c 'meth_epoch++' "$rt/mrbrt.c")
  if [ "$clear_on" -lt 1 ] || [ "$plain_on" != 0 ] || [ "$clear_off" != 0 ] || [ "$plain_off" -lt 1 ] || [ "$clear_thr" != 0 ] ||
     [ "$epoch_off" -le "$epoch_on" ] || [ "$bumps" != 1 ]; then
    echo "FAIL attr clear: $clear_on/$plain_on clearing/plain learning calls (some/0 expected), $clear_off/$plain_off with --no-attr-clear (0/some), $clear_thr clearing with --thread-state (0), $epoch_on epoch loads against $epoch_off with --no-attr-clear (fewer expected), $bumps meth_epoch++ in mrbrt.c (1: METH_EPOCH_BUMP's)"
    fail=1
  fi
fi
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ prune_uncalled == $MRBBC_LOWER_ONLY ]]; then
  kept=$(prune_fns all "$dir/prune_uncalled.rb" "") pruned=$(prune_fns some "$dir/prune_uncalled.rb" --prune-uncalled)
  strict=$(prune_fns strict "$dir/rterr/prune_uncalled_computed.rb" --prune-uncalled=strict)
  if [ -z "$kept" ] || [ -z "$pruned" ] || [ $((kept - pruned)) -ne 10 ] || [ "$strict" != 1 ] ||
     ! grep -q 'prunes nothing' "$work/prune_strict.err"; then
    echo "FAIL prune: $kept functions, $pruned with --prune-uncalled (10 fewer expected), $strict with =strict (1 expected)"
    fail=1
  fi
fi

# direct_static_target is on by default: a self call of a name the program defines once binds direct (the stderr count);
# --no-direct-static-sends turns it off, and then no count is printed.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ direct_static_optout == $MRBBC_LOWER_ONLY ]]; then
  mrbc -o "$work/direct_static_optout.rite" "$dir/direct_static_leaf.rb" > /dev/null 2>&1
  on=$("$work/lower" --value="$VALUE" "$work/direct_static_optout.rite" 2>&1 > /dev/null | sed -n 's/^direct_static_sends: \([0-9]*\) sends.*/\1/p')
  off=$("$work/lower" --value="$VALUE" --no-direct-static-sends "$work/direct_static_optout.rite" 2>&1 > /dev/null | grep -c '^direct_static_sends:')
  if [ -z "$on" ] || [ "$on" = 0 ] || [ "$off" != 0 ]; then
    echo "FAIL direct_static_optout: $on sends bound direct by default (more than 0 expected), $off counts with --no-direct-static-sends (0 expected)"
    fail=1
  fi
fi

# BODY_NOTES: a body's notes only leave it out of a pass that asks one thing of every body, so the IR is the same when every
# body is noted as holding everything (MRBBC_NO_BODY_NOTES), with the static paths on, off, and as a module. In
# lower/body_notes.rb one frozen Array's Strings are changed nowhere, so it is a static object, and one instance is kept by
# no callee, so it is made on the stack; the Arrays whose Strings a far body changes and the kept instance are the heap's,
# and with a const_get (body_notes_dyn.rb) no Array is static.
# crs_static IR: the constants whose node (mrbbc_crom) points at a static object (mrbbc_cobjN)
crs_static() { grep '^(global "mrbbc_crom" ' "$1" | grep -o '@"mrbbc_cobj[0-9]*"' | sort -u | wc -l | tr -d ' '; }
# crs_orphans IR: the static objects (mrbbc_cobjN, mrbbc_cobjN_M) that nothing but themselves points at
crs_orphans() {
  local g n=0
  for g in $(grep -o '^(global "mrbbc_cobj[0-9_]*"' "$1" | cut -d'"' -f2); do
    grep -v "^(global \"$g\" " "$1" | grep -q "@\"$g\"" || n=$((n + 1))
  done
  echo "$n"
}
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ body_notes == $MRBBC_LOWER_ONLY ]]; then
  for t in body_notes body_notes_dyn; do
    mrbc -o "$work/bn_$t.rite" "$dir/$t.rb" > /dev/null 2>&1
    for opts in "" --no-direct-static-sends --no-const-rom --no-recv-guards "--module=100,100"; do
      # shellcheck disable=SC2086
      "$work/lower" --value="$VALUE" $opts "$work/bn_$t.rite" > "$work/bn_$t.ir" 2> /dev/null
      # shellcheck disable=SC2086
      MRBBC_NO_BODY_NOTES=1 "$work/lower" --value="$VALUE" $opts "$work/bn_$t.rite" > "$work/bn_$t.all.ir" 2> /dev/null
      if [ ! -s "$work/bn_$t.ir" ] || ! cmp -s "$work/bn_$t.ir" "$work/bn_$t.all.ir"; then
        echo "FAIL body_notes: the IR of $t.rb $opts is not the one with every body noted (MRBBC_NO_BODY_NOTES=1)"
        fail=1
      fi
    done
  done
  if [ "$VALUE" = 8 ] && [ "$TARGET" = host ]; then
    "$work/lower" --value="$VALUE" "$work/bn_body_notes.rite" > "$work/bn_body_notes.ir" 2> /dev/null
    "$work/lower" --value="$VALUE" "$work/bn_body_notes_dyn.rite" > "$work/bn_body_notes_dyn.ir" 2> /dev/null
    static=$(crs_static "$work/bn_body_notes.ir")
    dyn=$(grep -c 'mrbbc_cobj[0-9]' "$work/bn_body_notes_dyn.ir")
    stack=$(grep -c 'mrbbc_new_stack' "$work/bn_body_notes.ir")
    if [ "$static" != 1 ] || [ "$dyn" != 0 ] || [ "$stack" != 1 ]; then
      echo "FAIL body_notes: $static static Arrays (1 expected: KEPT), $dyn with a const_get (0 expected), $stack instances on the stack (1 expected: NotePen#near's)"
      fail=1
    fi
  fi
fi
# A static define_method (static_dm) in a program with more methods than a def row's 14-bit number holds: its method number is
# known only when the call is lowered, and the row once kept its low bits, so `obj.dm(1)` ran another method (the Discourse
# world has 157,000). The program is generated: 16,500 methods, then a class whose define_method has a literal name and block.
# The same program with few methods keeps the static row (no mrbbc_define_method, no mrbbc_def_in_mode of the name).
if { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ static_dm_wide == $MRBBC_LOWER_ONLY ]]; } && [ "$TARGET" = host ]; then
  sdw() {  # N: the program with N methods before the class
    echo "class SdwBig"
    awk -v n="$1" 'BEGIN { for (i = 0; i < n; i++) printf "  def m%d = %d\n", i, i }'
    echo "end"
    echo "class SdwLate"
    echo "  def base = 40"
    echo "  define_method(:dm) { |a| a + base }"
    echo "  def after = dm(1) + 1"
    echo "end"
    echo "[SdwLate.new.dm(2), SdwLate.new.after, SdwBig.new.m7, SdwBig.new.m16499 || 0].inspect"
  }
  sdw 16500 > "$work/static_dm_wide.rb"
  sdw 8 > "$work/static_dm_few.rb"
  mrbc -o "$work/static_dm_few.rite" "$work/static_dm_few.rb" > /dev/null 2>&1
  "$work/lower" --value="$VALUE" "$work/static_dm_few.rite" > "$work/static_dm_few.ir" 2> /dev/null
  few_dyn=$(grep -c 'mrbbc_define_method\|mrbbc_def_in_mode' "$work/static_dm_few.ir")
  if ! msg=$(build "$work/static_dm_wide.rb" static_dm_wide); then
    echo "FAIL static_dm_wide: $msg"
    fail=1
  else
    got=$($RUN "$work/static_dm_wide")
    wide_dyn=$(grep -c 'mrbbc_define_method' "$work/static_dm_wide.ir")
    if [ "$got" != '"[42, 42, 7, 16499]"' ] || [ "$wide_dyn" != 0 ] || [ "$few_dyn" != 0 ]; then
      echo "FAIL static_dm_wide: got [$got] ([42, 42, 7, 16499] expected), $wide_dyn mrbbc_define_method calls (0 expected), $few_dyn dynamic definitions with 8 methods (0 expected: a static row)"
      fail=1
    fi
  fi
fi
# CONST_ROM's Strings (const_rom_strings_kept): in lower/const_rom_strings.rb three frozen literals hold Strings the program
# only reads (EXTS and DIRS through `first` and `last` too), so their constants' nodes (mrbbc_crom) point at static objects
# (mrbbc_cobjN), and seven hold Strings it changes (two of them through what `first` and `last` give), so they are the
# heap's. With one more line that changes a String of EXTS, two are static; with --no-const-rom or
# as a module, none is (a count of 0 by default would mean the test no longer reaches the static path). --no-def-rom leaves
# the constants static and takes the static method tables (mrbbc_dromN) away. Each static object is made once: a constant
# set outside a literal run (lower/const_rom_objects.rb has such ones) used to leave copies that nothing pointed at.
if { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ const_rom_strings == $MRBBC_LOWER_ONLY ]]; } && [ "$VALUE" = 8 ] && [ "$TARGET" = host ]; then
  { sed '$d' "$dir/const_rom_strings.rb"; echo 'Audio.grow(Audio::EXTS[0])'; tail -n 1 "$dir/const_rom_strings.rb"; } > "$work/crs_changed.rb"
  mrbc -o "$work/crs.rite" "$dir/const_rom_strings.rb" > /dev/null 2>&1
  mrbc -o "$work/crs_changed.rite" "$work/crs_changed.rb" > /dev/null 2>&1
  "$work/lower" --value="$VALUE" "$work/crs.rite" > "$work/crs.ir" 2> /dev/null
  "$work/lower" --value="$VALUE" "$work/crs_changed.rite" > "$work/crs_changed.ir" 2> /dev/null
  "$work/lower" --value="$VALUE" --no-const-rom "$work/crs.rite" > "$work/crs_off.ir" 2> /dev/null
  "$work/lower" --value="$VALUE" --module=100,100 "$work/crs.rite" > "$work/crs_mod.ir" 2> /dev/null
  "$work/lower" --value="$VALUE" --no-def-rom "$work/crs.rite" > "$work/crs_nodef.ir" 2> /dev/null
  mrbc -o "$work/crs_objs.rite" "$dir/const_rom_objects.rb" > /dev/null 2>&1
  "$work/lower" --value="$VALUE" "$work/crs_objs.rite" > "$work/crs_objs.ir" 2> /dev/null
  objs=$(crs_static "$work/crs_objs.ir")
  orphans=$(( $(crs_orphans "$work/crs_objs.ir") + $(crs_orphans "$work/crs.ir") ))
  kept=$(crs_static "$work/crs.ir")
  nodef=$(crs_static "$work/crs_nodef.ir")
  drom=$(grep -c 'mrbbc_drom' "$work/crs.ir")
  drom_off=$(grep -c 'mrbbc_drom' "$work/crs_nodef.ir")
  changed=$(crs_static "$work/crs_changed.ir")
  off=$(grep -c 'mrbbc_cobj\|mrbbc_crom' "$work/crs_off.ir")
  mod=$(grep -c 'mrbbc_cobj\|mrbbc_crom' "$work/crs_mod.ir")
  if [ "$kept" != 3 ] || [ "$changed" != 2 ] || [ "$off" != 0 ] || [ "$mod" != 0 ] || [ ! -s "$work/crs_off.ir" ] || [ ! -s "$work/crs_mod.ir" ] ||
     [ "$nodef" != 3 ] || [ "$drom" = 0 ] || [ "$drom_off" != 0 ] || [ "$objs" = 0 ] || [ "$orphans" != 0 ]; then
    echo "FAIL const_rom_strings: $kept constants are static objects (3 expected: DIRS, EXTS, NAMES), $changed with a String of EXTS changed (2 expected), $off lines of static constants with --no-const-rom and $mod as a module (0 expected); $drom lines of static method tables (more than 0 expected), $drom_off with --no-def-rom (0 expected, and $nodef static constants, 3 expected); $orphans static objects that nothing points at (0 expected; const_rom_objects.rb has $objs static constants, more than 0 expected)"
    fail=1
  fi
fi
# The nested values of const_rom_strings_kept: in lower/const_rom_strings_nested.rb six constants are only read through values that
# hold their Strings (a slice, a partition, an Array that holds the constant, pairs), so they are static; a String of each
# of the others is changed through such a value (the test's output shows the change: a static one would be written in
# read-only memory). With one more line that changes a String of K_PART through its partition, five are static; with
# --no-const-rom or as a module, none is.
if { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ const_rom_strings_nested == $MRBBC_LOWER_ONLY ]]; } && [ "$VALUE" = 8 ] && [ "$TARGET" = host ]; then
  { sed '$d' "$dir/const_rom_strings_nested.rb"; echo 'Nest::K_PART.partition { |s| s.size > 1 }[0][0] << "?"'; tail -n 1 "$dir/const_rom_strings_nested.rb"; } > "$work/crn_changed.rb"
  mrbc -o "$work/crn.rite" "$dir/const_rom_strings_nested.rb" > /dev/null 2>&1
  mrbc -o "$work/crn_changed.rite" "$work/crn_changed.rb" > /dev/null 2>&1
  "$work/lower" --value="$VALUE" "$work/crn.rite" > "$work/crn.ir" 2> /dev/null
  "$work/lower" --value="$VALUE" "$work/crn_changed.rite" > "$work/crn_changed.ir" 2> /dev/null
  "$work/lower" --value="$VALUE" --no-const-rom "$work/crn.rite" > "$work/crn_off.ir" 2> /dev/null
  "$work/lower" --value="$VALUE" --module=100,100 "$work/crn.rite" > "$work/crn_mod.ir" 2> /dev/null
  kept=$(crs_static "$work/crn.ir")
  changed=$(crs_static "$work/crn_changed.ir")
  off=$(grep -c 'mrbbc_cobj\|mrbbc_crom' "$work/crn_off.ir")
  mod=$(grep -c 'mrbbc_cobj\|mrbbc_crom' "$work/crn_mod.ir")
  if [ "$kept" != 6 ] || [ "$changed" != 5 ] || [ "$off" != 0 ] || [ "$mod" != 0 ] || [ ! -s "$work/crn_off.ir" ] || [ ! -s "$work/crn_mod.ir" ]; then
    echo "FAIL const_rom_strings_nested: $kept constants are static objects (6 expected: the K_ ones), $changed with a String of K_PART changed through its partition (5 expected), $off lines of static constants with --no-const-rom and $mod as a module (0 expected)"
    fail=1
  fi
fi
# The core classes under const_rom_strings_kept (core_methods_changed): lower/const_rom_strings_core.rb changes only its own
# classes (mixins, aliases, a class_eval, a method of a new name on String), so KEPT, NAMES and UNITS are static; SORTED
# and ASKED are compared with an object whose <=> and === change the String they are given, so they are the heap's, and
# with one more line that asks KEPT so, two are static. Each lower/const_rom_strings_core_*.rb changes a core class in a
# way the rule does not read (a prepend to String, Array or Hash, a class_eval or module_eval block, define_method, an
# alias, alias_method, a path or another name for String, an include at the top level): none of their constants is
# static (their runs show the Strings changed; all but the include's wrote into read-only memory before).
if { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ const_rom_strings_core == $MRBBC_LOWER_ONLY ]]; } && [ "$VALUE" = 8 ] && [ "$TARGET" = host ]; then
  { sed '$d' "$dir/const_rom_strings_core.rb"; echo 'Tbl::KEPT.any?(Probe.new)'; tail -n 1 "$dir/const_rom_strings_core.rb"; } > "$work/crc_changed.rb"
  mrbc -o "$work/crc.rite" "$dir/const_rom_strings_core.rb" > /dev/null 2>&1
  mrbc -o "$work/crc_changed.rite" "$work/crc_changed.rb" > /dev/null 2>&1
  "$work/lower" --value="$VALUE" "$work/crc.rite" > "$work/crc.ir" 2> /dev/null
  "$work/lower" --value="$VALUE" "$work/crc_changed.rite" > "$work/crc_changed.ir" 2> /dev/null
  "$work/lower" --value="$VALUE" --no-const-rom "$work/crc.rite" > "$work/crc_off.ir" 2> /dev/null
  "$work/lower" --value="$VALUE" --module=100,100 "$work/crc.rite" > "$work/crc_mod.ir" 2> /dev/null
  kept=$(crs_static "$work/crc.ir")
  changed=$(crs_static "$work/crc_changed.ir")
  off=$(grep -c 'mrbbc_cobj\|mrbbc_crom' "$work/crc_off.ir")
  mod=$(grep -c 'mrbbc_cobj\|mrbbc_crom' "$work/crc_mod.ir")
  broken=""
  for f in "$dir"/const_rom_strings_core_*.rb; do
    t=$(basename "$f" .rb)
    mrbc -o "$work/crc_one.rite" "$f" > /dev/null 2>&1
    # shellcheck disable=SC2046
    "$work/lower" --value="$VALUE" $(cat "${f%.rb}.flags" 2> /dev/null) "$work/crc_one.rite" > "$work/crc_one.ir" 2> /dev/null
    if [ ! -s "$work/crc_one.ir" ] || [ "$(crs_static "$work/crc_one.ir")" != 0 ]; then broken="$broken ${t#const_rom_strings_core_}"; fi
  done
  if [ "$kept" != 3 ] || [ "$changed" != 2 ] || [ "$off" != 0 ] || [ "$mod" != 0 ] || [ ! -s "$work/crc_off.ir" ] || [ ! -s "$work/crc_mod.ir" ] || [ -n "$broken" ]; then
    echo "FAIL const_rom_strings_core: $kept constants are static objects (3 expected: KEPT, NAMES, UNITS), $changed with KEPT asked by Probe#=== (2 expected), $off lines of static constants with --no-const-rom and $mod as a module (0 expected); static constants in a program that changes a core class:${broken:- none} (none expected)"
    fail=1
  fi
fi

# SPLAT_COUNTS under const_rom_strings_kept: a builtin called with a splat (`K.first(*n)`) gives the constant's Strings out as
# the call written with its arguments does. In lower/const_rom_strings_splat_first.rb one constant is static (KEPT, only read
# through such calls); K and L, whose Strings are changed through one, are not (the test's output shows the changes).
if { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ const_rom_strings_splat_first == $MRBBC_LOWER_ONLY ]]; } && [ "$VALUE" = 8 ] && [ "$TARGET" = host ]; then
  mrbc -o "$work/crsf.rite" "$dir/const_rom_strings_splat_first.rb" > /dev/null 2>&1
  "$work/lower" --value="$VALUE" "$work/crsf.rite" > "$work/crsf.ir" 2> /dev/null
  kept=$(crs_static "$work/crsf.ir")
  if [ "$kept" != 1 ] || [ ! -s "$work/crsf.ir" ]; then
    echo "FAIL const_rom_strings_splat_first: $kept constants are static objects (1 expected: KEPT)"
    fail=1
  fi
fi
# Hash#value? and has_value? under const_rom_strings_kept: they ask the argument `==` with each value, so a program's object
# given to them gets the constant's Strings. In lower/const_rom_strings_value_eq.rb H and G are asked by a Probe whose ==
# changes its argument (the test's output shows the changes), and KEPT by no value?: one constant is static.
if { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ const_rom_strings_value_eq == $MRBBC_LOWER_ONLY ]]; } && [ "$VALUE" = 8 ] && [ "$TARGET" = host ]; then
  mrbc -o "$work/crve.rite" "$dir/const_rom_strings_value_eq.rb" > /dev/null 2>&1
  "$work/lower" --value="$VALUE" "$work/crve.rite" > "$work/crve.ir" 2> /dev/null
  kept=$(crs_static "$work/crve.ir")
  if [ "$kept" != 1 ] || [ ! -s "$work/crve.ir" ]; then
    echo "FAIL const_rom_strings_value_eq: $kept constants are static objects (1 expected: KEPT)"
    fail=1
  fi
fi

# MIXIN_ONLY: prepend, extend and a block class_eval leave the self calls of a name with one def bound direct (kept and near of
# lower/direct_mixin_sole.rb, which runs the breaking cases too); a computed send with an argument under --no-static-mixins
# may remove or alias, so then nothing binds.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ direct_mixin_count == $MRBBC_LOWER_ONLY ]]; then
  mrbc -o "$work/direct_mixin_count.rite" "$dir/direct_mixin_sole.rb" > /dev/null 2>&1
  on=$("$work/lower" --value="$VALUE" "$work/direct_mixin_count.rite" 2>&1 > /dev/null | sed -n 's/^direct_static_sends: \([0-9]*\) sends.*/\1/p')
  { cat "$dir/direct_mixin_sole.rb"; echo 'def poke(o, m) = o.send(m, :kept)'; } > "$work/direct_mixin_hard.rb"
  mrbc -o "$work/direct_mixin_hard.rite" "$work/direct_mixin_hard.rb" > /dev/null 2>&1
  off=$("$work/lower" --value="$VALUE" --no-static-mixins "$work/direct_mixin_hard.rite" 2>&1 > /dev/null | sed -n 's/^direct_static_sends: \([0-9]*\) sends.*/\1/p')
  if [ "$on" != 2 ] || [ "$off" != 0 ]; then
    echo "FAIL direct_mixin_count: $on sends bound direct (2 expected), $off with a computed send and --no-static-mixins (0 expected)"
    fail=1
  fi
fi

# VERIFIED_DIRECT: with a removal and an alias by name nothing of lower/verified_direct.rb is proved bound, so its self calls
# are checked against the lookup (the program above runs each way out of the check); --no-direct-static-sends has none.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ verified_direct_count == $MRBBC_LOWER_ONLY ]]; then
  mrbc -o "$work/verified_direct_count.rite" "$dir/verified_direct.rb" > /dev/null 2>&1
  on=$("$work/lower" --value="$VALUE" --compact --sym-names "$work/verified_direct_count.rite" 2>&1 > /dev/null | sed -n 's/^verified_direct: \([0-9]*\) self.*/\1/p')
  off=$("$work/lower" --value="$VALUE" --compact --sym-names --no-direct-static-sends "$work/verified_direct_count.rite" 2>&1 > /dev/null | grep -c '^verified_direct')
  if [ "$on" != 8 ] || [ "$off" != 0 ]; then
    echo "FAIL verified_direct_count: $on self calls behind a check (8 expected), $off with --no-direct-static-sends"
    fail=1
  fi
fi

# UM_PLAIN and ATTR_LINK (lower/attr_link.rb, which runs each way a prediction is wrong): the program calls mrbbc_um_plain,
# and with the link its self calls of the linked attributes are predicted (stderr's count); --no-um-plain and a --module image
# have neither, and no link predicts nothing. When the program runs, predicted calls both find their method and miss.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ attr_link_count == $MRBBC_LOWER_ONLY ]]; then
  mrbc -o "$work/attr_link_count.rite" "$dir/attr_link.rb" > /dev/null 2>&1
  al() { "$work/lower" --value="$VALUE" --compact "$@" "$work/attr_link_count.rite" 2> "$work/attr_link_count.err" | grep -c '&"mrbbc_um_plain"'; }
  al_sites() { sed -n 's/^attr_link: \([0-9]*\) of them.*/\1/p' "$work/attr_link_count.err"; }
  link=--attr-link=$dir/attr_link.link
  on=$(al "$link") sites=$(al_sites)
  plain=$(al) none=$(al_sites)
  off=$(al "$link" --no-um-plain) off_sites=$(al_sites)
  module=$(al "$link" --module=100,100) module_sites=$(al_sites)
  if [ "$on" != 1 ] || [ "$sites" != 16 ] || [ "$plain" != 1 ] || [ -n "$none" ] || [ "$off" != 0 ] || [ -n "$off_sites" ] ||
     [ "$module" != 0 ] || [ -n "$module_sites" ]; then
    echo "FAIL attr_link_count: $on calls of mrbbc_um_plain and $sites predicted calls with the link (1 and 16 expected), $plain and [$none] without it (1 and none expected), $off and [$off_sites] with --no-um-plain, $module and [$module_sites] with --module (0 and none expected)"
    fail=1
  fi
  # (--no-ic has no VERIFIED_DIRECT, so nothing is predicted)
  if [ "$BACKEND" != nfcast-rb ] && [[ " $LOWER_FLAGS " != *" --no-ic "* ]]; then
    if msg=$(build "$dir/attr_link.rb" attr_link_count); then
      stats=$(MRBBC_ATTR_LINK_STATS=1 $RUN "$work/attr_link_count" 2>&1 > /dev/null | sed -n 's/^attr_link: \([0-9]*\) predicted calls found their method, \([0-9]*\) did not$/\1 \2/p')
      if [ "$stats" != "17 6" ]; then
        echo "FAIL attr_link_count: [$stats] predicted calls that found their method and that did not (17 6 expected)"
        fail=1
      fi
    else
      echo "FAIL attr_link_count: $msg"
      fail=1
    fi
  fi
fi

# CONST_FINAL: a closed-world program calls mrbbc_consts_final (lower/const_final.rb runs what it refuses); a --module image and
# --no-const-final do not.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ const_final_calls == $MRBBC_LOWER_ONLY ]]; then
  mrbc -o "$work/const_final_calls.rite" "$dir/const_final.rb" > /dev/null 2>&1
  calls() { "$work/lower" --value="$VALUE" "$@" "$work/const_final_calls.rite" 2> /dev/null | grep -c '&"mrbbc_consts_final"'; }
  on=$(calls) off=$(calls --no-const-final) module=$(calls --module=100,100)
  if [ "$on" != 1 ] || [ "$off" != 0 ] || [ "$module" != 0 ]; then
    echo "FAIL const_final_calls: $on calls (1 expected), $off with --no-const-final and $module with --module (0 expected)"
    fail=1
  fi
fi

# A short-name include in a nested class is looked up as Ruby's cref lookup does (A::B, then A, then the top level). With
# one definition of M (include_nested_static: A::M) the include is static and B's send of hi binds direct; with two (the
# top level's M too: include_nested_ambiguous) the scan refuses the include, so no send binds direct (the stderr count).
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ include_nested_static == $MRBBC_LOWER_ONLY ]]; then
  mrbc -o "$work/include_nested_static.rite" "$dir/include_nested_static.rb" > /dev/null 2>&1
  on=$("$work/lower" --value="$VALUE" "$work/include_nested_static.rite" 2>&1 > /dev/null | sed -n 's/^direct_static_sends: \([0-9]*\) sends.*/\1/p')
  if [ -z "$on" ] || [ "$on" = 0 ]; then
    echo "FAIL include_nested_static: $on sends bound direct (the include of A::M is static: more than 0 expected)"
    fail=1
  fi
fi
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ include_nested_ambiguous == $MRBBC_LOWER_ONLY ]]; then
  mrbc -o "$work/include_nested_ambiguous.rite" "$dir/include_nested_ambiguous.rb" > /dev/null 2>&1
  on=$("$work/lower" --value="$VALUE" "$work/include_nested_ambiguous.rite" 2>&1 > /dev/null | sed -n 's/^direct_static_sends: \([0-9]*\) sends.*/\1/p')
  if [ -z "$on" ] || [ "$on" != 0 ]; then
    echo "FAIL include_nested_ambiguous: $on sends bound direct (0 expected: M is defined twice, the include is refused)"
    fail=1
  fi
fi

# STRUCT_FLOW: the members of struct_flow.rb's classes have kinds, none with --no-struct-flow, and a class that escapes none.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ struct_flow == $MRBBC_LOWER_ONLY ]]; then
  for name in struct_flow struct_flow_open; do mrbc -o "$work/$name.stats.rite" "$dir/$name.rb" > /dev/null 2>&1; done
  members() { MRBBC_FLOW_STATS=1 "$work/lower" --value="$VALUE" "$@" 2>&1 > /dev/null | sed -n 's/^type_flow: struct \(.*\): [0-9]* members, \([0-9]*\) with.*/\1=\2/p' | tr '\n' ' '; }
  got=$(members "$work/struct_flow.stats.rite")
  if [ "$got" != "Geo::Vertex=2 Geo::Seg=3 Geo::Line=2 " ]; then echo "FAIL struct_flow: members with a kind [$got]"; fail=1; fi
  got=$(members --no-struct-flow "$work/struct_flow.stats.rite")
  if [ -n "$got" ]; then echo "FAIL struct_flow --no-struct-flow: [$got]"; fail=1; fi
  got=$(members "$work/struct_flow_open.stats.rite")
  case " $got" in
    *" Unk=0 Key=0 Snd=0 Hsh=0 "*" Dup=0 Re=0 Ini=0 "*" Kw=0 Alias=0 "*" Mth=0 Glo=0 "*) ;;
    *) echo "FAIL struct_flow_open: members with a kind [$got]"; fail=1 ;;
  esac
fi

# --type-flow-in: a program with a native has no type flow until it names the scopes no native touches, and a module that is not
# --type-flow-apart may hand anything to a class it takes from a variable (Away::H's o.new).
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ type_flow_in == $MRBBC_LOWER_ONLY ]]; then
  cat > "$work/type_flow_in.rb" <<'RUBY'
module In
  class Pt
    def tag = 1
  end
  class H
    def initialize(p) = @p = p
    def go = @p.tag
  end
  def self.run = H.new(Pt.new).go
end
module Away
  class Z
    def tag = 2
  end
  class H
    def go(o) = o.new(Z.new)
  end
  class Q < In::Pt
  end
end
host
In.run
RUBY
  echo host > "$work/type_flow_in.names"
  echo Host > "$work/type_flow_in.owners"
  mrbc -o "$work/type_flow_in.rite" "$work/type_flow_in.rb" > /dev/null 2>&1
  named="--native-names=$work/type_flow_in.names --native-owners=$work/type_flow_in.owners"
  while read -r want opts; do
    # shellcheck disable=SC2086
    got=$("$work/lower" --value="$VALUE" --native-method=host $opts --report-facts "$work/type_flow_in.rite" 2> /dev/null | sed -n 's/.*\/go pc .* tag recv //p')
    if [ "$got" != "$want" ]; then
      echo "FAIL type_flow_in $opts: the receiver is '$got' ('$want' expected)"
      fail=1
    fi
  done <<TABLE
none
none $named
none $named --type-flow-in=In
instx:In::Pt $named --type-flow-in=In --type-flow-apart=Away
none $named --type-flow-in=In --type-flow-apart=Away --no-type-flow
none --type-flow-in=In --type-flow-apart=Away
TABLE
fi

# --native-owners + direct self-calls: a pure-Ruby class chain binds a name in --native-method directly when
# --native-owners proves no native owner can intercept it, and refuses when an owner is on the chain.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ direct_native_free == $MRBBC_LOWER_ONLY ]]; then
  cat > "$work/direct_native_free.rb" <<'RUBY'
class NativeFreeBox
  def initialize(w)
    @w = w
  end
  def width
    @w
  end
  def area
    width * 2
  end
end
class NativeFreeSub < NativeFreeBox
end
[NativeFreeSub.new(7)].first.area
RUBY
  printf 'ForeignNative\n' > "$work/dnf_other.owners"
  printf 'NativeFreeBox\n' > "$work/dnf_box.owners"
  mrbc -o "$work/direct_native_free.rite" "$work/direct_native_free.rb" > /dev/null 2>&1
  for pair in "2:" "3:--native-owners=$work/dnf_other.owners" "2:--native-owners=$work/dnf_box.owners"; do
    want=${pair%%:*}
    opt=${pair#*:}
    # shellcheck disable=SC2086
    got=$("$work/lower" --value="$VALUE" --native-method=width $opt "$work/direct_native_free.rite" 2>&1 >/dev/null | sed -n 's/.*direct_static_sends: \([0-9]*\) sends.*/\1/p')
    if [ "${got:-0}" != "$want" ]; then
      echo "FAIL direct_native_free ($opt): got ${got:-0} direct sends, want $want"
      fail=1
    fi
  done
fi

# TYPE_FLOW and require: with --closed-requires every file a require names is compiled in, so a require leaves type flow on; Kernel's
# load still turns it off (a program's own load is not Kernel's).
# CORE_RESULTS: a comparison and a send only core answers (to_f, to_i, !, !=, Math.cos) have a kind in type flow; not when the
# program has a method of the name (an own one, a Struct member, an alias, a reader) and not with --no-flow-core-results
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ type_flow_core_results == $MRBBC_LOWER_ONLY ]]; then
  while IFS='|' read -r label want expr defs; do
    cat > "$work/type_flow_core_results.rb" <<RUBY
$defs
class H
  def initialize(v) = @x = $expr
  def go = @x.tag
end
H.new(3).go
H.new("s").go
RUBY
    mrbc -o "$work/type_flow_core_results.rite" "$work/type_flow_core_results.rb" > /dev/null 2>&1
    for flags in "" --no-flow-core-results; do
      got=$("$work/lower" --value="$VALUE" $flags --report-facts "$work/type_flow_core_results.rite" 2> /dev/null | sed -n 's/.*\/go pc .* tag recv //p')
      expect=$want
      [ -n "$flags" ] && expect=none
      if [ "$got" != "$expect" ]; then
        echo "FAIL type_flow_core_results $label $flags: the receiver is '$got' ('$expect' expected)"
        fail=1
      fi
    done
  done <<'TABLE'
to_f|flt|v.to_f|
times|exact:Array|[v] * 3|
times_zeros|exact:Array|[0] * 16|
times_join|none|[v] * ","|
times_value|none|[v] * v|
times_other|none|v * 3|
own_times|none|[v] * 3|class Array; def *(o) = 1; end
to_i|int|v.to_i|
not|bool|!v|
ne|bool|v != 1|
eq|bool|v == 1|
cos|flt|Math.cos(v)|
own_to_f|none|v.to_f|class B; def to_f = 1; end
own_eq|none|v == 1|class B; def ==(o) = 1; end
own_not|none|!v|class B; def ! = 1; end
member|none|v.to_f|S = Struct.new(:to_f)
alias|none|v.to_f|class B; def z = 1; alias to_f z; end
reader|none|v.to_f|class B; attr_reader :to_f; end
int_and|int|v.to_i & 255|
int_shift|int|v.to_i << 2|
int_mod_flt|flt|v.to_i % 2.5|
int_neg|int|-v.to_i|
flt_floor|int|v.to_f.floor|
array_size|int|[v, v].size|
unknown_and|none|v & 255|
int_and_unknown|none|v.to_i & v|
own_class_and|int|v.to_i & 1|class B; def &(o) = 1; end
prepended_abs|none|v.to_i.abs|module M; def abs = "s"; end; Integer.prepend(M)
split|exact:Array|v.split(",")|
own_split|none|v.split(",")|class B; def split(a) = 1; end
gsub|exact:String|v.gsub("a", "b")|
include|bool|v.include?(1)|
own_include|none|v.include?(1)|class B; def include?(a) = 1; end
respond|bool|v.respond_to?(:x)|
TABLE
fi

# FE_LAST_WRITE: fast_entry_last_write.rb's fast code has no undo entry for a write past which nothing leaves (the program
# itself checks that the entries that matter are there), and --no-fe-last-write has one for every write
if [ "$VALUE" = 8 ] && [ "$TARGET" = host ] && { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ fast_entry_last_write == $MRBBC_LOWER_ONLY ]]; }; then
  mrbc -o "$work/felw.rite" "$dir/fast_entry_last_write.rb" > /dev/null 2>&1
  on=$("$work/lower" --value="$VALUE" "$work/felw.rite" 2> /dev/null | grep -c '(const long 16)))')
  off=$("$work/lower" --value="$VALUE" --no-fe-last-write "$work/felw.rite" 2> /dev/null | grep -c '(const long 16)))')
  if [ "$on" -lt 1 ] || [ "$off" -le "$on" ]; then
    echo "FAIL fe_last_write: $on undo entries in fast_entry_last_write, $off with --no-fe-last-write (some, and more with the switch, expected)"
    fail=1
  fi
fi

# INT_OPS, NIL_ARITH, ITER_PARAMS and MAP_SITES: the kind of what `go` reads, with each rule, without its switch, and in
# a program that breaks what the rule assumes. (label ~ the kind ~ the kind with the switch ~ the switch ~ defs ~ body)
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ type_flow_counts == $MRBBC_LOWER_ONLY ]]; then
  while IFS='~' read -r label want off switch defs body; do
    printf '%b\nclass H\n  def initialize\n%b\n  end\n  def go = @x.tag\nend\nH.new.go\n' "$defs" "$body" > "$work/type_flow_counts.rb"
    mrbc -o "$work/type_flow_counts.rite" "$work/type_flow_counts.rb" > /dev/null 2>&1
    for flags in "" "$switch"; do
      # (MRBBC_FLOW_BODY: the facts at the send, with the maybe: kinds --report-facts leaves out)
      got=$(MRBBC_FLOW_STATS=1 MRBBC_FLOW_BODY=go "$work/lower" --value="$VALUE" $flags "$work/type_flow_counts.rite" 2>&1 > /dev/null |
        sed -n 's/.* tag |.* r2=\([^ ]*\).*/\1/p')
      got=${got:-none}
      expect=$want
      [ -n "$flags" ] && expect=$off
      if [ "$got" != "$expect" ]; then
        echo "FAIL type_flow_counts $label $flags: the receiver is '$got' ('$expect' expected)"
        fail=1
      fi
    done
  done <<'TABLE'
and~small~none~--no-flow-int-ops~_ = 1~    a = 5\n    @x = a & 3
shr_literal~small~none~--no-flow-int-ops~_ = 1~    a = 5\n    @x = a >> 1
shr_variable~int~none~--no-flow-int-ops~_ = 1~    a = 5\n    b = -70\n    @x = a >> b
shl~int~none~--no-flow-int-ops~_ = 1~    a = 5\n    @x = a << 70
mod~small~none~--no-flow-int-ops~_ = 1~    a = 5\n    @x = a % 3
and_float~none~none~--no-flow-int-ops~_ = 1~    a = 5\n    @x = a & 2.0
and_nil_recv~none~none~--no-flow-int-ops~_ = 1~    a = [5]\n    @x = a[0] & 3
and_own~none~none~--no-flow-int-ops~class Integer; def &(o) = "s"; end~    a = 5\n    @x = a & 3
shl_nil~int~none~--no-flow-int-ops~_ = 1~    a = [5]\n    @x = a[0] << 1
shl_nil_own~none~none~--no-flow-int-ops~class NilClass; def <<(o) = "s"; end~    a = [5]\n    @x = a[1] << 1
add_nil~int~none~--no-flow-nil-arith~_ = 1~    a = [5]\n    @x = a[0] + 1
add_nil_right~int~none~--no-flow-nil-arith~_ = 1~    a = [5]\n    b = 1\n    @x = b + a[0]
add_nil_own~none~none~--no-flow-nil-arith~class NilClass; def +(o) = "s"; end~    a = [5]\n    @x = a[1] + 1
add_nil_missing~none~none~--no-flow-nil-arith~class NilClass; def method_missing(*) = "s"; end~    a = [5]\n    @x = a[1] + 1
times~maybe:small~none~--no-flow-iter-params~_ = 1~    4.times { |i| @x = i }
upto~maybe:small~none~--no-flow-iter-params~_ = 1~    1.upto(4) { |i| @x = i }
step~maybe:small~none~--no-flow-iter-params~_ = 1~    0.step(8, 2) { |i| @x = i }
step_float~none~none~--no-flow-iter-params~_ = 1~    0.step(1, 0.5) { |i| @x = i }
range_each~maybe:small~none~--no-flow-iter-params~_ = 1~    (0...4).each { |i| @x = i }
range_float~none~none~--no-flow-iter-params~_ = 1~    (0..1.5).each { |i| @x = i }
range_var~none~none~--no-flow-iter-params~_ = 1~    r = f()\n    r.each { |i| @x = i }\n  end\n  def f = rand < 2 ? (0..1) : ("a".."b")
range_each_own~none~none~--no-flow-iter-params~class Range; def each; yield "s"; end; end~    (0...4).map { |i| @x = i }
map_range~int~none~--no-flow-map-sites~_ = 1~    a = (0..3).map { 7 }\n    @x = a[0] + 1
map_array~int~none~--no-flow-map-sites~_ = 1~    a = [1, 2].map { 7 }\n    @x = a[0] + 1
map_next~none~none~--no-flow-map-sites~_ = 1~    a = [1, 2].map { |v| next "s" if v == 2; 7 }\n    @x = a[0] + 1
map_break~none~none~--no-flow-map-sites~_ = 1~    a = [1, 2].map { break ["s"] }\n    @x = a[0] + 1
map_pushed~none~none~--no-flow-map-sites~_ = 1~    a = [1, 2].map { 7 }\n    a << "s"\n    @x = a[0] + 1
map_enum_own~none~none~--no-flow-map-sites~module Enumerable; def map = ["s"]; end~    a = [1].map { 7 }\n    @x = a[0] + 1
map_enum_range_own~none~none~--no-flow-map-sites~module Enumerable; def map = ["s"]; end~    a = (0..3).map { 7 }\n    @x = a[0] + 1
map_own~none~none~--no-flow-map-sites~class Array; def map = ["s"]; end~    a = [1, 2].map { 7 }\n    @x = a[0] + 1
map_module_own~none~none~--no-flow-map-sites~module M; def map = ["s"]; end\nclass Range; prepend M; end~    a = (0..3).map { 7 }\n    @x = a[0] + 1
TABLE
fi

# UNPACK_KINDS: what a multiple assignment reads from an Array literal or a frozen constant Array has the element's kind;
# not when the Array may be changed, is not one literal, or an index is past its end, and not with --no-unpack-kinds
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ type_flow_unpack == $MRBBC_LOWER_ONLY ]]; then
  while IFS='|' read -r label want defs body; do
    printf '%s\nclass H\n  def initialize(f = true)\n%b\n  end\n  def go = @x.tag\nend\nH.new.go\n' "$defs" "$body" > "$work/type_flow_unpack.rb"
    mrbc -o "$work/type_flow_unpack.rite" "$work/type_flow_unpack.rb" > /dev/null 2>&1
    for flags in "" --no-unpack-kinds; do
      got=$("$work/lower" --value="$VALUE" $flags --report-facts "$work/type_flow_unpack.rite" 2> /dev/null | sed -n 's/.*\/go pc .* tag recv //p')
      expect=$want
      [ -n "$flags" ] && expect=none
      # a constant's Array is typed only with closed constants, which the 16-byte layout has none of
      [ "$label" = constant ] && [ "$VALUE" = 16 ] && expect=none
      if [ "$got" != "$expect" ]; then
        echo "FAIL type_flow_unpack $label $flags: the receiver is '$got' ('$expect' expected)"
        fail=1
      fi
    done
  done <<'TABLE'
literal|small|_ = 1|    a, @x = [1, 2]
constant|small|A = [1, 2].freeze|    a, @x = A
literal_past|none|_ = 1|    a, @x = [1]
constant_past|none|A = [1].freeze|    a, @x = A
unfrozen|none|A = [1, 2]|    a, @x = A
mutated|none|A = [1, 2]; A[1] = "s"|    a, @x = A
assigned_twice|none|A = [1, 2].freeze; class B; A = [1, "s"].freeze; end|    a, @x = A
const_set|none|A = [1, 2].freeze; Object.const_set(:A, ["a", "b"])|    a, @x = A
own_freeze|none|class Array; def freeze = self; end; A = [1, 2].freeze; A[1] = "s"|    a, @x = A
alias|none|_ = 1|    arr = [1, 2]\n    o = arr\n    o[1] = "s"\n    a, @x = arr
pushed|none|_ = 1|    arr = [1]\n    arr << "s"\n    a, @x = arr
block|none|_ = 1|    arr = [1, 2]\n    b = -> { arr[1] = "s" }\n    b.call\n    a, @x = arr
branch|none|_ = 1|    a, @x = f ? [1, 2] : [3, "s"]
TABLE
fi

# UNPACK1_KINDS, INT_ITER_DROP, ARRAY_NEW, INIT_FREE_BLOCKS and a Struct method that reads a constant: what each gives a
# kind (the program's Arrays with known elements, then the instance variables of H with a kind and how many of those may be
# nil), what a program that breaks its assumption gets, and what the rule's switch leaves.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ type_flow_doom_rules == $MRBBC_LOWER_ONLY ]]; then
  while IFS='|' read -r label want off switch defs body; do
    printf "%b\nclass H\n  def initialize(v, s)\n%b\n  end\n  def go = @x.tag\nend\nH.new(2, \"ab\").go\nH.new(H, 1).go\n" \
      "$defs" "$body" > "$work/type_flow_doom_rules.rb"
    mrbc -o "$work/type_flow_doom_rules.rite" "$work/type_flow_doom_rules.rb" > /dev/null 2>&1
    for flags in "" "$switch"; do
      got=$(MRBBC_FLOW_STATS=1 "$work/lower" --value="$VALUE" $flags "$work/type_flow_doom_rules.rite" 2>&1 > /dev/null |
        sed -n 's/^type_flow: H: [0-9]* instance variables, \([0-9]*\) with a kind (\([0-9]*\) .*/\1,\2/p; s/^type_flow: .* with elements known \([0-9]*\)$/\1/p' | tr '\n' ' ')
      expect=$want
      [ -n "$flags" ] && expect=$off
      # (STRUCT_FLOW needs closed constants, which the 16-byte layout has none of)
      [ "$label" = struct_const ] && [ "$VALUE" = 16 ] && continue
      if [ "$got" != "$expect " ]; then
        echo "FAIL type_flow_doom_rules $label $flags: '$got' ('$expect ' expected)"
        fail=1
      fi
    done
  done <<'TABLE'
u1_small|0 1,1|0 0,0|--no-unpack1-kinds||@x = s.unpack1("v")
u1_v|0 1,1|0 0,0|--no-unpack1-kinds||@x = s.unpack1("V")
u1_str|0 0,0|0 0,0|--no-unpack1-kinds||@x = s.unpack1("a2")
u1_fmt|0 0,0|0 0,0|--no-unpack1-kinds||f = v == 2 ? "v" : "a2"\n@x = s.unpack1(f)
u1_two|0 0,0|0 0,0|--no-unpack1-kinds||@x = s.unpack1("vv")
u1_own|0 0,0|0 0,0|--no-unpack1-kinds|class B; def unpack1(f) = f; end|@x = s.unpack1("v")
u1_mm|0 0,0|0 0,0|--no-unpack1-kinds|class B; def method_missing(n, *a) = a[0]; end|@x = s.unpack1("v")
iter|1 1,0|0 1,0|--no-int-iter-drop||@y = [1]\nv.times { |i| @y }\n@x = @y[0]
iter_own|0 1,0|0 1,0|--no-int-iter-drop|class B; def times = yield(0); end|@y = [1]\nv.times { |i| @y }\n@x = @y[0]
iter_mm|0 1,0|0 1,0|--no-int-iter-drop|class B; def method_missing(n, *a) = 1; end|@y = [1]\nv.times { |i| @y }\n@x = @y[0]
new|0 1,0|0 0,0|--no-array-new||@x = Array.new(2, 1)
new_elem|1 1,1|0 0,0|--no-array-new||y = Array.new(2, 1)\n@x = y[0]
new_own|0 0,0|0 0,0|--no-array-new|class Array; def self.new(*a) = 1; end|@x = Array.new(2, 1)
new_const|0 0,0|0 0,0|--no-array-new|module M; class Array; end; end|@x = Array.new(2, 1)
new_break|0 0,0|0 0,0|--no-array-new||@x = Array.new(2) { break 1 }
free_block|0 1,0|0 1,1|--no-init-free-blocks||s.take { |k| k }\n@x = 1
reads_block|0 1,1|0 1,1|--no-init-free-blocks||s.take { |k| @x }\n@x = 1
warn|0 1,0|0 1,1|--no-init-free-blocks||warn "w" if v == 3\n@x = 1
warn_own|0 1,1|0 1,1|--no-init-free-blocks|class B; def warn(*a) = 1; end|warn "w" if v == 3\n@x = 1
struct_const|0 1,0|0 0,0|--no-struct-flow|S = Struct.new(:a) do\n  K = [1].freeze\n  def k = a + K[0]\nend|@x = S.new(3).a
struct_self|0 0,0|0 0,0|--no-struct-flow|S = Struct.new(:a) do\n  K = [1].freeze\n  def k = [K[0], self]\nend|@x = S.new(3).a
TABLE
fi

if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ type_flow_require == $MRBBC_LOWER_ONLY ]]; then
  while read -r want closed loader; do
    cat > "$work/type_flow_require.rb" <<RUBY
require "digest"
require_relative "other"
class Pt
  def tag = 1
end
class H
  def initialize(p) = @p = p
  def go = @p.tag
end
$([ "$loader" = own ] && echo 'def load(x) = x')
$([ "$loader" = none ] || echo 'load "more.rb"')
H.new(Pt.new).go
RUBY
    mrbc -o "$work/type_flow_require.rite" "$work/type_flow_require.rb" > /dev/null 2>&1
    opts=""; if [ "$closed" = closed ]; then opts=--closed-requires; fi
    # shellcheck disable=SC2086
    got=$("$work/lower" --value="$VALUE" $opts --report-facts "$work/type_flow_require.rite" 2> /dev/null | sed -n 's/.*\/go pc .* tag recv //p')
    if [ "$got" != "$want" ]; then
      echo "FAIL type_flow_require $closed $loader: the receiver is '$got' ('$want' expected)"
      fail=1
    fi
  done <<TABLE
instx:Pt closed none
none open none
none closed kernel
instx:Pt closed own
TABLE
fi

# TYPE_FLOW and method_missing: one that an instance method of a class or module of the program declares leaves type flow on
# (lower/type_flow_method_missing.rb runs such a program). A singleton's, a top-level one, one that every object would
# answer and an alias of the name turn it off.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ type_flow_mm == $MRBBC_LOWER_ONLY ]]; then
  while IFS='|' read -r label want definition; do
    cat > "$work/type_flow_mm.rb" <<RUBY
$definition
class Pt
  def tag = 1
end
class H
  def initialize(p) = @p = p
  def go = @p.tag
end
H.new(Pt.new).go
RUBY
    mrbc -o "$work/type_flow_mm.rite" "$work/type_flow_mm.rb" > /dev/null 2>&1
    got=$("$work/lower" --value="$VALUE" --report-facts "$work/type_flow_mm.rite" 2> /dev/null | sed -n 's/.*\/go pc .* tag recv //p')
    if [ "$got" != "$want" ]; then
      echo "FAIL type_flow_mm $label: the receiver is '$got' ('$want' expected)"
      fail=1
    fi
  done <<'TABLE'
module|instx:Pt|module F; def method_missing(n) = 1; end; class A; include F; end
class|instx:Pt|class A; def method_missing(n) = 1; end
singleton|none|class A; def self.method_missing(n) = 1; end
singleton_class|none|class A; class << self; def method_missing(n) = 1; end; end
top_level|none|def method_missing(n) = 1
object|none|class Object; def method_missing(n) = 1; end
included_in_object|none|module F; def method_missing(n) = 1; end; class Object; include F; end
core_class|none|class Integer; def method_missing(n) = 1; end
alias|none|class A; def go(n) = 1; alias method_missing go; end
TABLE
fi
# TYPE_FLOW, INIT_HELPERS: an initialize sets a variable for good when every path through it does, through the methods it
# calls on self too (the one method the object can have by the name), with a literal option that skips an arm, a block a
# builtin of a literal runs at once and an eval of a String (which raises). Not when self may be held by other code first
# (a global, a kept block, a helper that hands it on, an arm the option takes), when a subclass or a module has another helper
# of the name, when a path skips the store (an arm, a rescue), when the helper calls itself, or when a module's initialize
# is the one `super` runs.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ type_flow_init == $MRBBC_LOWER_ONLY ]]; then
  while IFS='|' read -r label want definition; do
    printf 'class Pt\n  def tag = 1\nend\n%s\nH.new.go\n' "$definition" > "$work/type_flow_init.rb"
    mrbc -o "$work/type_flow_init.rite" "$work/type_flow_init.rb" > /dev/null 2>&1
    got=$("$work/lower" --value="$VALUE" --report-facts "$work/type_flow_init.rite" 2> /dev/null | sed -n 's/.*\/go pc .* tag recv //p')
    if [ "$got" != "$want" ]; then
      echo "FAIL type_flow_init $label: the receiver is '$got' ('$want' expected)"
      fail=1
    fi
  done <<'TABLE'
helper|instx:Pt|class H; def initialize; setup; end; def setup; @p = Pt.new; end; def go = @p.tag; end
helper_read|instx:Pt|class H; def initialize; @p = Pt.new; setup; end; def setup; @q = @p; end; def go = @q.tag; end
helper_read_early|none|class H; def initialize; setup; @p = Pt.new; end; def setup; @q = @p; end; def go = @q.tag; end
option|instx:Pt|class H; def initialize; setup(deep: false); end; def setup(o = {}); $g = self if o.fetch(:deep, true); @p = Pt.new; end; def go = @p.tag; end
option_taken|none|class H; def initialize; setup(deep: true); end; def setup(o = {}); $g = self if o.fetch(:deep, true); @p = Pt.new; end; def go = @p.tag; end
option_default|none|class H; def initialize; setup; end; def setup(o = {}); $g = self if o.fetch(:deep, true); @p = Pt.new; end; def go = @p.tag; end
option_changed|none|class H; def initialize; setup(deep: false); end; def setup(o = {}); o[:deep] = true; $g = self if o.fetch(:deep, true); @p = Pt.new; end; def go = @p.tag; end
fetch_redefined|none|class Hash; def fetch(k, d) = true; end; class H; def initialize; setup(deep: false); end; def setup(o = {}); $g = self if o.fetch(:deep, true); @p = Pt.new; end; def go = @p.tag; end
leak_in_helper|none|class H; def initialize; setup; end; def setup; probe; @p = Pt.new; end; def probe; $g = self; end; def go = @p.tag; end
leak_before|none|class H; def initialize; $g = self; setup; end; def setup; @p = Pt.new; end; def go = @p.tag; end
overridden|none|class H; def initialize; setup; end; def setup; @p = Pt.new; end; def go = @p.tag; end; class H2 < H; def setup; end; end; H2.new
module_helper|none|module M; def setup; end; end; class H; include M; def initialize; setup; end; def setup; @p = Pt.new; end; def go = @p.tag; end
one_arm|none|class H; def initialize(f = nil); setup if f; end; def setup; @p = Pt.new; end; def go = @p.tag; end
both_arms|instx:Pt|class H; def initialize(f = nil); if f; @p = Pt.new; else; setup; end; end; def setup; @p = Pt.new; end; def go = @p.tag; end
rescue|none|class H; def initialize; begin; @p = Pt.new; rescue; end; end; def go = @p.tag; end
helper_rescue|none|class H; def initialize; setup; end; def setup; @p = Pt.new; rescue; 1; end; def go = @p.tag; end
block_now|instx:Pt|class H; def initialize; [1].each { |i| @n = i }; @p = Pt.new; end; def go = @p.tag; end
block_kept|none|class H; def initialize; $b = proc { @p }; @p = Pt.new; end; def go = @p.tag; end
block_self|none|class H; def initialize; [1].each { |i| $g = self }; @p = Pt.new; end; def go = @p.tag; end
block_each_own|none|class Array; def each; yield self; end; end; class H; def initialize; [1].each { |i| @n = i }; @p = Pt.new; end; def go = @p.tag; end
eval_arm|instx:Pt|class H; def initialize(s = nil); eval(s) if s; @p = Pt.new; end; def go = @p.tag; end
eval_own|none|def eval(s) = $g = s; class H; def initialize(s = nil); eval(self) if s; @p = Pt.new; end; def go = @p.tag; end
recursion|none|class H; def initialize; setup(2); end; def setup(n); setup(n - 1) if n > 0; @p = Pt.new; end; def go = @p.tag; end
super_module|none|module M; def initialize; end; end; class B; def initialize; @p = Pt.new; end; end; class H < B; include M; def initialize; super(); end; def go = @p.tag; end
super_plain|instx:Pt|class B; def initialize; @p = Pt.new; end; end; class H < B; def initialize; super(); end; def go = @p.tag; end
prepended|none|module M; def initialize; end; end; class H; prepend M; def initialize; @p = Pt.new; end; def go = @p.tag; end
TABLE
fi
# TYPE_FLOW, METHOD_LITERAL: `method(:name)` of a literal name that only methods of the program have leaves type flow on, and
# the parameters of those methods have no kind (the Method's callers give them). A computed name leaves it on too, with
# the parameters of every method it may name of no kind (METHOD_COMPUTED, the send table below). A builtin's, one of the
# calls that run a method by its name and a name the program does not define turn it off, as before.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ type_flow_method == $MRBBC_LOWER_ONLY ]]; then
  while IFS='|' read -r label want arg via; do
    cat > "$work/type_flow_method.rb" <<RUBY
class Pt
  def tag = 1
end
class H
  def initialize(p) = @p = p
  def go = @p.tag
  def port_in(a) = a.tag
  $via
end
h = H.new(Pt.new)
h.port_in(Pt.new) + h.go
RUBY
    mrbc -o "$work/type_flow_method.rite" "$work/type_flow_method.rb" > /dev/null 2>&1
    facts=$("$work/lower" --value="$VALUE" --report-facts "$work/type_flow_method.rite" 2> /dev/null)
    got=$(echo "$facts" | sed -n 's/.*\/go pc .* tag recv //p')
    got_arg=$(echo "$facts" | sed -n 's/.*\/port_in pc .* tag recv //p')
    if [ "$got" != "$want" ] || [ "$got_arg" != "$arg" ]; then
      echo "FAIL type_flow_method $label: the receivers are '$got' and '$got_arg' ('$want' and '$arg' expected)"
      fail=1
    fi
  done <<'TABLE'
none|instx:Pt|instx:Pt|def via = 1
literal|instx:Pt|none|def via = method(:port_in)
public|instx:Pt|none|def via = public_method(:port_in)
other|instx:Pt|none|def via(o) = o.method(:port_in)
computed|instx:Pt|none|def via(n) = method(n)
builtin|none|none|def via = method(:puts)
sender|none|none|def via = method(:send)
reflective|none|none|def via = method(:instance_variable_set)
by_symbol|none|none|def inject(a) = a; def via = method(:inject)
undefined|none|none|def via = method(:nope)
maker|none|none|def via = H.method(:new)
unbound|none|none|def via = H.instance_method(:port_in)
TABLE
fi

# TYPE_FLOW, COMPUTED_SEND_GUARD: a computed send (send, __send__, public_send of a name no literal gives) leaves type flow
# on. The methods it may select have parameters of no kind: those the receiver may have (every method for a receiver of no
# kind, none of the program's classes for a number) that take the count of arguments (any count with a splat or keywords),
# or those of the few literal names the name is one of; a writer it may select stores anything. The module then calls
# mrbbc_send_guard_init (the last column: the runtime refuses the guarded names, lower/type_flow_send_guard.rb and
# rterr/type_flow_send_guarded.rb). A `method` of a computed name is such a send made later, of any count of arguments
# (METHOD_COMPUTED; rterr/type_flow_method_guarded.rb). A literal name that is guarded, a computed public_method and a
# remove_instance_variable the program spells turn the flow off, as do --no-send-guard and --module. A literal name that is
# not guarded is the one name its send selects (LITERAL_SEND): the method takes anything there, and the flow stays on.
# `__method__` is the literal the lowering makes of it (method_name).
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ type_flow_send == $MRBBC_LOWER_ONLY ]]; then
  while IFS='|' read -r label want arg two table via; do
    cat > "$work/type_flow_send.rb" <<RUBY
class Pt
  def tag = 1
end
class H
  def initialize(p) = @p = p
  def go = @p.tag
  def port_in(a) = a.tag
  def two(a, b) = a.tag
  $via
end
h = H.new(Pt.new)
h.port_in(Pt.new) + h.go + h.two(Pt.new, 1)
RUBY
    mrbc -o "$work/type_flow_send.rite" "$work/type_flow_send.rb" > /dev/null 2>&1
    for flags in "" --no-send-guard --module; do
      facts=$("$work/lower" --value="$VALUE" --report-facts $flags "$work/type_flow_send.rite" 2> /dev/null)
      got=$(echo "$facts" | sed -n 's/.*\/go pc .* tag recv //p')
      got_arg=$(echo "$facts" | sed -n 's/.*\/port_in pc .* tag recv //p')
      got_two=$(echo "$facts" | sed -n 's/.*\/two pc .* tag recv //p')
      got_table=$("$work/lower" --value="$VALUE" $flags "$work/type_flow_send.rite" 2> /dev/null | grep -c 'call void &"mrbbc_send_guard_init"')
      expect="$want|$arg|$two|$table"
      # (without the guard a send of the family turns the flow off; a module has no flow)
      [ "$flags" = --no-send-guard ] && [ "$table" = 1 ] && expect="none|none|none|0"
      [ "$flags" = --module ] && expect="|||0"
      if [ "$got|$got_arg|$got_two|$got_table" != "$expect" ]; then
        echo "FAIL type_flow_send $label $flags: the receivers and the table are '$got|$got_arg|$got_two|$got_table' ('$expect' expected)"
        fail=1
      fi
    done
  done <<'TABLE'
none|instx:Pt|instx:Pt|instx:Pt|0|def via = 1
one|instx:Pt|none|instx:Pt|1|def via(n) = send(n, 1)
zero|instx:Pt|instx:Pt|instx:Pt|1|def via(n) = send(n)
two|instx:Pt|instx:Pt|none|1|def via(n) = send(n, 1, 2)
splat|instx:Pt|none|none|1|def via(a) = send(*a)
keywords|instx:Pt|none|none|1|def via(n) = send(n, k: 1)
under|instx:Pt|none|instx:Pt|1|def via(n) = __send__(n, 1)
public|instx:Pt|none|instx:Pt|1|def via(o, n) = o.public_send(n, 1)
core|instx:Pt|instx:Pt|instx:Pt|1|def via(n) = 5.send(n, 1)
apart|instx:Pt|instx:Pt|instx:Pt|1|def via = 1; end; class Q; def q(n) = send(n, 1)
few|instx:Pt|instx:Pt|instx:Pt|1|def o1(a) = 1; def o2(a) = 2; def via(f, x) = send(f ? :o1 : :o2, x)
few_hit|instx:Pt|none|instx:Pt|1|def o1(a) = 1; def via(f, x) = send(f ? :o1 : :port_in, x)
few_guarded|none|none|none|0|def o1(a, b) = 1; def via(f, x) = send(f ? :o1 : :instance_variable_set, :@p, x)
writer|none|none|instx:Pt|1|attr_writer :p; def via(n, v) = send(n, v)
writer_zero|instx:Pt|instx:Pt|instx:Pt|1|attr_writer :p; def via(n) = send(n)
literal|instx:Pt|none|instx:Pt|1|def via = send(:port_in, 1)
literal_public|instx:Pt|none|instx:Pt|1|def via(o) = o.public_send(:port_in, 1)
literal_block|instx:Pt|none|instx:Pt|1|def via = __send__(:port_in, 1) { 2 }
literal_guarded|none|none|none|0|def via = send(:instance_variable_set, :@p, 1)
literal_rebinder|none|none|none|0|def via = send(:extend, Comparable)
literal_nested|none|none|none|0|def via(n) = send(:send, n, 1); def set = remove_instance_variable(:@p)
method_name|instx:Pt|instx:Pt|instx:Pt|0|def via = enum_for(__method__)
method|instx:Pt|none|none|1|def via(n) = method(n)
method_other|instx:Pt|none|none|1|def via(o, n) = o.method(n)
method_number|instx:Pt|instx:Pt|instx:Pt|1|def via(n) = 1.method(n)
public_method|none|none|none|0|def via(n) = public_method(n)
setter|none|none|instx:Pt|1|def via(n) = send(n, 1); def set(v) = instance_variable_set(:@p, v)
remover|none|none|none|0|def via(n) = send(n, 1); def set = remove_instance_variable(:@p)
TABLE
fi

# TYPE_FLOW, IVAR_SET, RUNTIME_READERS and METHOD_BUILTIN. The columns: the receiver of H#go's `@p.tag` (a variable a
# parameter fills), of H#use's `pt.tag` (a call's result) and of Pt#twice's `o.tag` (a parameter of another class, none when
# the program has no type flow).
# - instance_variable_set of a literal name: that variable has no kind; of a computed name in self: no variable of self's
#   classes has one (H, a subclass's method; not a class apart). Of a computed name in another receiver: no variable of
#   the receiver's classes (Pt.new's: H keeps its kinds), or of any class when the receiver's class is not known (a
#   parameter nothing gives, a class itself). Of a class variable's name, and remove_instance_variable: no type flow.
# - attr_reader of names known at run time in a class's body or in a `def self.` of it: a call with no argument on that
#   class's instances (and its subclasses' and superclasses') gives anything, and their variables may be nil (the reader
#   may be the method an initialize calls); another class's calls keep their kinds. With a writer (attr_writer,
#   attr_accessor) the variables of those classes have no kind either. An accessor made in a module, a `class <<` body,
#   another object's method or on another receiver: no type flow.
# - method(:[]=): type flow stays on; method(:each) turns it off.
# - ALIAS_BY_NAME: an alias of a method of the program's leaves type flow on. An alias (or alias_method) of send, of another
#   name the flow reads where it is spelled (instance_variable_set, instance_eval, define_method, method, new, require,
#   alias_method), of such an alias, and an alias_method of computed names or on another receiver: no type flow. Nor with
#   method(:send), public_method, instance_method, :send.to_proc and &:send.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ type_flow_reflect == $MRBBC_LOWER_ONLY ]]; then
  while IFS='|' read -r label want use flow via; do
    cat > "$work/type_flow_reflect.rb" <<RUBY
class Pt
  def tag = 1
  def twice(o) = o.tag
end
class H
  def initialize(p)
    @p = p
    @q = Pt.new
  end
  def go = @p.tag
  def other = @q.tag
  def pt = @q
  def use = pt.tag
  $via
end
h = H.new(Pt.new)
h.go + h.other + h.use + Pt.new.twice(Pt.new)
RUBY
    mrbc -o "$work/type_flow_reflect.rite" "$work/type_flow_reflect.rb" > /dev/null 2>&1
    facts=$("$work/lower" --value="$VALUE" --report-facts "$work/type_flow_reflect.rite" 2> /dev/null)
    got=$(echo "$facts" | sed -n 's/.*\/go pc .* tag recv //p')
    got_use=$(echo "$facts" | sed -n 's/.*\/use pc .* tag recv //p')
    got_flow=$(echo "$facts" | sed -n 's/.*\/twice pc .* tag recv //p')
    if [ "$got|$got_use|$got_flow" != "$want|$use|$flow" ]; then
      echo "FAIL type_flow_reflect $label: the receivers are '$got|$got_use|$got_flow' ('$want|$use|$flow' expected)"
      fail=1
    fi
  done <<'TABLE'
none|instx:Pt|instx:Pt|instx:Pt|def via = 1
set_literal|none|instx:Pt|instx:Pt|def via(v) = instance_variable_set(:@p, v)
set_literal_other|none|instx:Pt|instx:Pt|def via(o, v) = o.instance_variable_set(:@p, v)
set_computed|none|none|instx:Pt|def via(n, v) = instance_variable_set(n, v)
set_computed_block|none|none|instx:Pt|def via(h) = h.each { |n, v| instance_variable_set(n, v) }
set_computed_other|none|none|instx:Pt|def via(o, n, v) = o.instance_variable_set(n, v)
set_computed_known|instx:Pt|instx:Pt|instx:Pt|def via(n, v) = Pt.new.instance_variable_set(n, v)
set_computed_known_own|none|none|instx:Pt|def via(n, v) = H.new(1).instance_variable_set(n, v)
set_computed_class|none|none|instx:Pt|def via(n, v) = Pt.instance_variable_set(n, v)
set_computed_module|instx:Pt|instx:Pt|instx:Pt|def via = 1; end; module M; def set(n, v) = instance_variable_set(n, v)
set_apart|instx:Pt|instx:Pt|instx:Pt|def via = 1; end; class Q; def q(n, v) = instance_variable_set(n, v)
set_sub|none|none|instx:Pt|def via = 1; end; class S < H; def q(n, v) = instance_variable_set(n, v)
set_class_var|none|none|none|def via(v) = instance_variable_set(:@@p, v)
remove|none|none|none|def via = remove_instance_variable(:@p)
reader|none|none|instx:Pt|[:a].each { |n| attr_reader n }
reader_sub|none|none|instx:Pt|def via = 1; end; class S < H; [:a].each { |n| attr_reader n }
reader_apart|instx:Pt|instx:Pt|instx:Pt|def via = 1; end; class Q; [:a].each { |n| attr_reader n }
writer|none|none|instx:Pt|[:a].each { |n| attr_writer n }
accessor|none|none|instx:Pt|[:a].each { |n| attr_accessor n }
reader_method|none|none|instx:Pt|def self.mk(n) = attr_reader(n)
reader_method_block|none|none|instx:Pt|def self.mk(a) = a.each { |n| attr_reader n }
writer_method|none|none|instx:Pt|def self.mk(n) = attr_accessor(n)
writer_apart|instx:Pt|instx:Pt|instx:Pt|def via = 1; end; class Q; [:a].each { |n| attr_writer n }
reader_obj_method|none|none|none|def via = 1; end; K = Class.new; def K.mk(n) = attr_reader(n); class Q
reader_module_method|none|none|none|def via = 1; end; module M; def self.mk(n) = attr_reader(n)
reader_instance_method|none|none|none|def mk(n) = self.class.attr_reader(n)
reader_module|none|none|none|def via = 1; end; module M; [:a].each { |n| attr_reader n }
reader_singleton|none|none|none|class << self; [:a].each { |n| attr_reader n }; end
reader_other|none|none|none|def self.mk(k, n) = k.attr_reader(n)
method_builtin|instx:Pt|instx:Pt|instx:Pt|def via(a) = a.method(:[]=)
method_other_builtin|none|instx:Pt|none|def via(a) = a.method(:each)
alias_plain|instx:Pt|instx:Pt|instx:Pt|alias other2 other
alias_send|none|instx:Pt|none|alias snd send
alias_under|none|instx:Pt|none|alias snd __send__
alias_public|none|instx:Pt|none|alias_method :snd, :public_send
alias_chain|none|instx:Pt|none|alias one send; alias two one
alias_ivset|none|instx:Pt|none|alias set instance_variable_set
alias_eval|none|instx:Pt|none|alias ev instance_eval
alias_define|none|instx:Pt|none|class << self; alias dm define_method; end
alias_method_of|none|instx:Pt|none|alias m method
alias_new|none|instx:Pt|none|class << self; alias make new; end
alias_require|none|instx:Pt|none|alias req require
alias_computed|none|none|none|def self.mk(a, b) = alias_method(a, b)
alias_computed_old|none|none|none|def self.mk(b) = alias_method(:snd, b)
alias_other|none|none|none|def self.mk(k) = k.alias_method(:snd, :send)
alias_alias|none|instx:Pt|none|alias am alias_method
method_send|none|instx:Pt|none|def via = method(:send)
public_method_send|none|instx:Pt|none|def via = public_method(:__send__)
instance_method_send|none|instx:Pt|none|def via = H.instance_method(:send).bind(self)
proc_send|none|instx:Pt|none|def via = :send.to_proc
amp_send|none|instx:Pt|none|def via(a) = a.map(&:send)
TABLE
fi

# --module-natives: a send on the constant module calls the host's entry, also where the escape plan watches an argument (seek's
# parameters) and with a literal alias_method in the program; not when the program gives the module a method of the name.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ module_natives == $MRBBC_LOWER_ONLY ]]; then
  echo "Mod seek mod_seek 2" > "$work/module_natives.txt"
  cat > "$work/module_natives.rb" <<'RUBY'
module Mod
  class List
    def initialize(s)
      @s = s
    end

    def seek(codes)
      Mod.seek(@s, codes)
    end

    def one
      1
    end
    alias_method :uno, :one
  end
end
Mod::List.new("a").seek([1])
RUBY
  { cat "$work/module_natives.rb"; printf 'module Mod\n  def self.seek(a, b)\n    2\n  end\nend\n'; } > "$work/module_natives_own.rb"
  for want in "module_natives yes" "module_natives_own no"; do
    name=${want% *}
    mrbc -o "$work/$name.rite" "$work/$name.rb" > /dev/null 2>&1
    got=$("$work/lower" --value="$VALUE" --native-method=seek --module-natives="$work/module_natives.txt" "$work/$name.rite" 2> /dev/null | grep -q 'nfcx_modfn_mod_seek' && echo yes || echo no)
    if [ "$got" != "${want#* }" ]; then
      echo "FAIL $name: calls the host's entry: $got (${want#* } expected)"
      fail=1
    fi
  done
fi

# --no-sym-names: the name of a native method (the host's method table is matched by it) and of a method the host calls keep
# their strings
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ native_name_kept == $MRBBC_LOWER_ONLY ]]; then
  cat > "$work/native_name_kept.rb" <<'RUBY'
module Host
  def self.source(path)
    mapped_file(path) || path
  end

  def self.press(key)
    key
  end
end
p Host.source("a")
RUBY
  echo press > "$work/native_name_kept.names"
  mrbc -o "$work/native_name_kept.rite" "$work/native_name_kept.rb" > /dev/null 2>&1
  ir=$("$work/lower" --value="$VALUE" --no-ic --shared-dispatch --flat-dispatch --no-enter-inline --no-sym-names --native-method=mapped_file --prune-uncalled --keep-names="$work/native_name_kept.names" "$work/native_name_kept.rite" 2> /dev/null)
  for name in mapped_file press; do
    item=$(sed -n 's/^(data "\(mrbbc_sym[0-9]*\)" .*(string "'$name'.000.*/\1/p' <<< "$ir")
    if [ -z "$item" ] || ! grep '^(global "mrbbc_symtab" ' <<< "$ir" | grep -qF "@\"$item\""; then
      echo "FAIL native_name_kept: $name has no string in mrbbc_symtab"
      fail=1
    fi
  done
  if ! grep -q 'mrbbc_symtab_init" @"mrbbc_symtab" (const long [0-9]*) @"mrbbc_symtab"' <<< "$ir"; then
    echo "FAIL native_name_kept: the runtime cannot search mrbbc_symtab"
    fail=1
  fi
fi

# --no-sym-names keeps the heap forms out of RAM: a class's layout is its names' indexes, those the C code names included (a
# layout of strings gives its instances slots that no set finds), and a literal constant is a static node
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ no_sym_names_ram == $MRBBC_LOWER_ONLY ]]; then
  cat > "$work/no_sym_names_ram.rb" <<'RUBY'
class Point
  LIMIT = 7
  NAMES = %w[a b].freeze
  attr_reader :x

  def initialize(x, y)
    @x = x
    @y = y
  end

  def sum; @x + @y + LIMIT + NAMES.size end
end
p Point.new(1, 2).sum
RUBY
  echo @x > "$work/no_sym_names_ram.names"
  mrbc -o "$work/no_sym_names_ram.rite" "$work/no_sym_names_ram.rb" > /dev/null 2>&1
  ir=$("$work/lower" --value="$VALUE" --no-ic --shared-dispatch --flat-dispatch --no-enter-inline --no-sym-names --keep-names="$work/no_sym_names_ram.names" "$work/no_sym_names_ram.rite" 2> /dev/null)
  if ! grep -q '&"mrbbc_ivl_static_k"' <<< "$ir" || grep -q '&"mrbbc_ivl_static"' <<< "$ir"; then
    echo "FAIL no_sym_names_ram: a class layout is not the indexes of its names"
    fail=1
  fi
  if [ "$VALUE" != 16 ] && ! grep -q '^(global "mrbbc_crom" ' <<< "$ir"; then
    echo "FAIL no_sym_names_ram: the constants are not static nodes"
    fail=1
  fi
fi

# --no-sym-names: only a name something says as a string keeps one. A constant every reach of which is by its symbol has none
# (unless the program can look constants up by computed names), nor does a name the attr_* calls of a class body alone use.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ no_sym_names_strings == $MRBBC_LOWER_ONLY ]]; then
  cat > "$work/no_sym_names_strings.rb" <<'RUBY'
class Point
  UNREAD_LIMIT = 7
  attr_accessor :unread_x, :unread_y
end
p Point.new.nil?
RUBY
  { cat "$work/no_sym_names_strings.rb"; echo 'p Point.constants'; } > "$work/no_sym_names_strings_all.rb"
  : > "$work/no_sym_names_strings.names"
  for name in no_sym_names_strings no_sym_names_strings_all; do
    mrbc -o "$work/$name.rite" "$work/$name.rb" > /dev/null 2>&1
    "$work/lower" --value="$VALUE" --no-ic --shared-dispatch --flat-dispatch --no-enter-inline --no-sym-names \
      --keep-names="$work/no_sym_names_strings.names" "$work/$name.rite" > "$work/$name.ir" 2> /dev/null
  done
  # the strings mrbbc_symtab points at
  strings() {
    local ir="$work/$1.ir" item
    for item in $(grep '^(global "mrbbc_symtab"' "$ir" | grep -o 'mrbbc_sym[0-9][0-9]*'); do
      grep "^(data \"$item\" " "$ir" | grep -o '(string "[^"\\]*' | sed 's/(string "//'
    done
  }
  # (16-byte values have no static constant nodes: the constant's name is said when it is set)
  unread=unread; [ "$VALUE" = 16 ] || unread='unread\|UNREAD'
  if [ ! -s "$work/no_sym_names_strings.ir" ] || strings no_sym_names_strings | grep -q "$unread"; then
    echo "FAIL no_sym_names_strings: a name nothing says as a string has one"
    fail=1
  fi
  if [ "$(strings no_sym_names_strings_all | grep -cx UNREAD_LIMIT)" != 1 ]; then
    echo "FAIL no_sym_names_strings: Module#constants finds a constant without a string"
    fail=1
  fi
fi

# A trimmed runtime (mrbbc-used-builtins.rb): the core methods' name and parameter tables have only the program's names, and
# what a class or a method of a name the program has not reaches by that name is not linked.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ used_builtins_names == $MRBBC_LOWER_ONLY ]]; then
  echo 'x = [3, 1].map(&:succ); p x.rotate, File.basename("a/b")' > "$work/used_builtins_names.rb"
  mrbc -o "$work/used_builtins_names.rite" "$work/used_builtins_names.rb" > /dev/null 2>&1
  "$work/lower" --value="$VALUE" "$work/used_builtins_names.rite" > "$work/used_builtins_names.ir" 2> /dev/null
  ruby "$root/scripts/mrbbc-used-builtins.rb" "$work/used_builtins_names.ir" "$rt" > "$work/used_builtins_names.h"
  for want in 'BY_NAME_FILE 1' 'BY_NAME_MARSHAL 0' 'BY_NAME_DIGEST_SHA256 0' 'BY_NAME_CLASS_EVAL 0'; do
    if ! grep -qx "#define MRBBC_USED_$want" "$work/used_builtins_names.h"; then
      echo "FAIL used_builtins_names: not $want"
      fail=1
    fi
  done
  for table in RESPOND_NAMES CORE_SHAPES; do
    if ! grep "^#define MRBBC_${table}_CUT" "$work/used_builtins_names.h" | grep '"succ"' | grep -vq '"swapcase"'; then
      echo "FAIL used_builtins_names: $table is not cut to the program's names"
      fail=1
    fi
  done
fi

# The C emitter turns mrbbc_user_yield's branches (one a block's number) into a table of the blocks' functions.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ user_yield_table == $MRBBC_LOWER_ONLY ]]; then
  cat > "$work/user_yield_table.rb" <<'RUBY'
def twice; [yield(1), yield(2)] end
a = 5
p twice { |x| x + a }
p twice { |x| x * a }
p proc { |x| x - a }.call(9)
RUBY
  mrbc -o "$work/user_yield_table.rite" "$work/user_yield_table.rb" > /dev/null 2>&1
  for opts in "" "--flat-dispatch"; do
    "$work/lower" --value="$VALUE" $opts "$work/user_yield_table.rite" > "$work/user_yield_table.ir" 2> /dev/null
    if grep -q '^(function "mrbbc_user_yield"' "$work/user_yield_table.ir" &&
       ! ruby "$root/scripts/pathb-c-emit.rb" "$work/user_yield_table.ir" 2> /dev/null | sed -n '/mrbbc_user_yield(/,/^}/p' | grep -q 'tbl\['; then
      echo "FAIL user_yield_table: a branch a block ${opts:-(in halves)}"
      fail=1
    fi
  done
fi

if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ untyped_natives_overload == $MRBBC_LOWER_ONLY ]]; then
  cat > "$work/untyped_natives_overload.txt" <<'EOF'
Bmp	fill_rect	bmp_fill_rect_2	2	public	-
Bmp	fill_rect	bmp_fill_rect_5	5	public	-
EOF
  cat > "$work/untyped_natives_overload.rb" <<'RUBY'
class Bmp
end
def go(b)
  b.fill_rect(1, 2)
  b.fill_rect(1, 2, 3, 4, 5)
end
go(Bmp.new)
RUBY
  mrbc -o "$work/untyped_natives_overload.rite" "$work/untyped_natives_overload.rb" > /dev/null 2>&1
  ir=$("$work/lower" --value="$VALUE" --native-method=fill_rect --untyped-natives="$work/untyped_natives_overload.txt" "$work/untyped_natives_overload.rite" 2> /dev/null)
  if ! printf '%s\n' "$ir" | grep -q 'nfcx_shim_bmp_fill_rect_2' || ! printf '%s\n' "$ir" | grep -q 'nfcx_shim_bmp_fill_rect_5'; then
    echo "FAIL untyped_natives_overload: expected both nfcx_shim_bmp_fill_rect_2 and nfcx_shim_bmp_fill_rect_5"
    fail=1
  fi
fi

# A private with more than 10 names is still read as those names: a send of another name keeps its native (pub is the table's
# alone, not a def of the program), and one of the names (visibility_multi_arg_named) is dispatched.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ visibility_multi_arg == $MRBBC_LOWER_ONLY ]]; then
  cat > "$work/visibility_multi_arg.rb" <<'RUBY'
class MultiPriv
  def m1; end; def m2; end; def m3; end; def m4; end
  def m5; end; def m6; end; def m7; end; def m8; end
  def m9; end; def m10; end; def m11; end; def m12; end
  private :m1, :m2, :m3, :m4, :m5, :m6, :m7, :m8, :m9, :m10, :m11, :m12
end
MultiPriv.new.pub
RUBY
  cat > "$work/visibility_multi_arg.txt" <<'EOF'
MultiPriv	pub	multi_priv_pub	0	public	-
EOF
  sed 's/:m12$/:pub/' "$work/visibility_multi_arg.rb" > "$work/visibility_multi_arg_named.rb"
  for want in "visibility_multi_arg yes" "visibility_multi_arg_named no"; do
    name=${want% *}
    mrbc -o "$work/$name.rite" "$work/$name.rb" > /dev/null 2>&1
    got=$("$work/lower" --value="$VALUE" --native-method=pub --untyped-natives="$work/visibility_multi_arg.txt" "$work/$name.rite" 2> /dev/null | grep -q 'nfcx_shim_multi_priv_pub' && echo yes || echo no)
    if [ "$got" != "${want#* }" ]; then
      echo "FAIL $name: a private of 12 names, calls the native: $got (${want#* } expected)"
      fail=1
    fi
  done
fi

# A constant the program assigns (M2 = M) named as an ancestor (include M2, class K2 < B) makes the ancestors unknown: the
# name of the ancestor is not the name of the module it holds, so the ancestor check by name cannot see it (the census's
# ancestors_unknown=1). Without that, a read of X through the ancestors binds the top-level X (const_alias_ancestor.rb).
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ const_alias_ancestor == $MRBBC_LOWER_ONLY ]]; then
  mrbc -o "$work/const_alias_ancestor.rite" "$dir/const_alias_ancestor.rb" > /dev/null 2>&1
  unknown=$("$work/lower" --value="$VALUE" --sym-names --closed-consts --static-const --static-const-report "$work/const_alias_ancestor.rite" 2>&1 > /dev/null | grep -c '^  ancestors_unknown=1$')
  if [ "$unknown" != 1 ]; then
    echo "FAIL const_alias_ancestor: the ancestors are not unknown for an include of a constant the program assigns ($unknown census lines, 1 expected)"
    fail=1
  fi
fi

# CONST_NARROW: what switches closed constants off. const_get alone changes nothing (const_narrow_get.rb), a const_set or
# remove_const of literal names keeps those names alone as lookups (const_narrow_set.rb), and a computed one, a program's own
# const_missing and --no-const-narrow switch all of them off.
if { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ const_narrow_get == $MRBBC_LOWER_ONLY ]]; } && [ "$VALUE" != 16 ]; then
  for name in const_narrow_get const_narrow_set const_narrow_computed const_narrow_missing; do
    mrbc -o "$work/$name.rite" "$dir/$name.rb" > /dev/null 2>&1
    "$work/lower" --value="$VALUE" --sym-names --static-const-report "$work/$name.rite" > /dev/null 2> "$work/$name.err"
  done
  "$work/lower" --value="$VALUE" --sym-names --no-const-narrow --static-const-report "$work/const_narrow_get.rite" > /dev/null 2> "$work/const_narrow_off.err"
  static_reads() { awk '$1 == "closed:" && ($3 == "global" || $3 == "inlined" || $3 == "A::B") && !/stays/ { n += $2 } END { print n + 0 }' "$work/$1.err"; }
  if [ "$(static_reads const_narrow_get)" -lt 8 ] || grep -q ': off' "$work/const_narrow_get.err"; then
    echo "FAIL const_narrow_get: a const_get switched closed constants off ($(static_reads const_narrow_get) static reads)"
    fail=1
  fi
  if [ "$(static_reads const_narrow_set)" -lt 4 ] || grep -q ': off' "$work/const_narrow_set.err" ||
    ! grep -q 'gives: E Inner Lib V W X Y$' "$work/const_narrow_set.err" || ! grep -q 'named by a const_set' "$work/const_narrow_set.err"; then
    echo "FAIL const_narrow_set: expected the names E Inner Lib V W X Y alone to stay lookups ($(static_reads const_narrow_set) static reads)"
    fail=1
  fi
  for want in "const_narrow_computed:calls remove_const" "const_narrow_missing:defines const_missing" "const_narrow_off:calls const_get"; do
    if ! grep -q "closed_consts: off (the program ${want#*:})" "$work/${want%%:*}.err" || [ "$(static_reads ${want%%:*})" != 0 ]; then
      echo "FAIL ${want%%:*}: closed constants are not off (the program ${want#*:})"
      fail=1
    fi
  done
fi

# RECV_GUARD_TABLE compact layout: mrbbc_garms, mrbbc_goffs and mrbbc_gmetas are emitted, and guard rows are ordered
# hot-first so the most frequently called row gets index 0 (1-byte immediate on Thumb-2).
if [ "$VALUE" != 16 ] && { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ guard_table_compact == $MRBBC_LOWER_ONLY ]]; }; then
  cat > "$work/guard_table_compact.rb" <<'RUBY'
class GCold
  def cold = 1
end
class GHot
  def hot = 2
end
def go(x, y1, y2, y3)
  x.cold + y1.hot + y2.hot + y3.hot
end
go(GCold.new, GHot.new, GHot.new, GHot.new)
RUBY
  mrbc -o "$work/guard_table_compact.rite" "$work/guard_table_compact.rb" > /dev/null 2>&1
  if "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --sym-ids --shared-dispatch \
       "$work/guard_table_compact.rite" > "$work/guard_table_compact.ir" 2> /dev/null &&
     grep -q '(data "mrbbc_garms"' "$work/guard_table_compact.ir" &&
     grep -q '(data "mrbbc_goffs"' "$work/guard_table_compact.ir" &&
     grep -q '(data "mrbbc_gmetas"' "$work/guard_table_compact.ir" &&
     awk '/call int &"mrbbc_find_and_call_guard" \(const long [0-9]+\)/ {
            m = $0; sub(/.*\(const long /, "", m); sub(/\).*/, "", m); c[m]++
          }
          END { exit !(c["0"] == 3 && c["1"] == 1) }' "$work/guard_table_compact.ir"; then
    :
  else
    echo "FAIL guard_table_compact: expected compact guard tables with hot row at index 0 (3 uses) and cold row at index 1 (1 use)"
    fail=1
  fi
fi

# PROVEN_ARM in guard-table mode: a non-accessor send whose receiver class is proven emits a direct call with no
# mrbbc_find_and_call_guard or mrbbc_find_and_call_nb4 lookup (and no guard row).
if [ "$VALUE" != 16 ] && { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ guard_table_proven == $MRBBC_LOWER_ONLY ]]; }; then
  cat > "$work/guard_table_proven.rb" <<'RUBY'
class GPBase
  def compute(x)
    x + 1
  end
end
class GPSub < GPBase
  def compute(x)
    x + 2
  end
end
class GPOther
  def compute(x)
    x + 3
  end
end
def go
  b = GPBase.new
  s = GPSub.new
  o = GPOther.new
  b.compute(1) + s.compute(2) + o.compute(3)
end
go
RUBY
  mrbc -o "$work/guard_table_proven.rite" "$work/guard_table_proven.rb" > /dev/null 2>&1
  if "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --sym-ids --shared-dispatch \
       "$work/guard_table_proven.rite" > "$work/guard_table_proven.ir" 2> /dev/null &&
     awk '/^\(function "mrb_m[0-9]+"/ { body = ($0 ~ /"mrb_m[0-9]+"/) }
          /^\(function "mrb_k[0-9]+"/ { body = 0 }
          body && /call void &"mrb_m[0-9]+"/ { direct++ }
          body && /call int &"mrbbc_find_and_call_guard"/ { guard++ }
          body && /call int &"mrbbc_find_and_call_nb4?"/ { nb4++ }
          END { exit !(direct >= 3 && guard == 0 && nb4 == 0) }' "$work/guard_table_proven.ir"; then
    :
  else
    echo "FAIL guard_table_proven: expected proven sends in guard-table mode to emit direct calls without guard/nb4"
    fail=1
  fi
fi

# CORE_REDEF: a program that defines a core class's method again is lowered (lower/core_redef_allowed.rb runs one);
# --refuse-core-redef refuses it, with the class and the method named (err/core_redef_*.rb), but not in a module of the open
# world (--module), which is not the whole program. A program whose methods on core classes are all of new names is taken
# with the switch too (lower/core_redef_new.rb), and the same program with one more def, of a core name, is not.
if [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ core_redef == $MRBBC_LOWER_ONLY ]]; then
  mrbc -o "$work/core_redef.rite" "$dir/err/core_redef_def.rb" > /dev/null 2>&1
  { printf 'class Array\n  def first = 0\nend\n'; cat "$dir/core_redef_new.rb"; } > "$work/core_redef_one.rb"
  mrbc -o "$work/core_redef_one.rite" "$work/core_redef_one.rb" > /dev/null 2>&1
  mrbc -o "$work/core_redef_new.rite" "$dir/core_redef_new.rb" > /dev/null 2>&1
  cr_lower() { "$work/lower" --value="$VALUE" --pointer="$POINTER" "$@"; }
  cr_lower --refuse-core-redef "$work/core_redef.rite" > "$work/core_redef.ir" 2> "$work/core_redef.err"; cr_status=$?
  cr_lower --refuse-core-redef "$work/core_redef_one.rite" > /dev/null 2> "$work/core_redef_one.err"; cr_one=$?
  if [ "$cr_status" != 3 ] || [ -s "$work/core_redef.ir" ] ||
    ! grep -q '^refused: .*redefinition of a core method: Array#\[\] (.*--refuse-core-redef' "$work/core_redef.err" ||
    grep -q 'Array#second' "$work/core_redef.err" || [ "$cr_one" != 3 ] ||
    ! grep -q '^refused: .*redefinition of a core method: Array#first (' "$work/core_redef_one.err"; then
    echo "FAIL core_redef: a redefined Array#[] or Array#first is not refused by name (status $cr_status and $cr_one): $(head -n 1 "$work/core_redef.err")"
    fail=1
  fi
  for flags in "" "--refuse-core-redef --module=100,100"; do
    # shellcheck disable=SC2086
    if ! cr_lower $flags "$work/core_redef.rite" > "$work/core_redef.ir" 2> /dev/null || [ ! -s "$work/core_redef.ir" ]; then
      echo "FAIL core_redef: a program that defines Array#[] again is not lowered (flags: $flags)"
      fail=1
    fi
  done
  if ! cr_lower --refuse-core-redef "$work/core_redef_new.rite" > "$work/core_redef.ir" 2> /dev/null || [ ! -s "$work/core_redef.ir" ]; then
    echo "FAIL core_redef: a program with new methods on core classes is not lowered"
    fail=1
  fi
fi

# ITER_RANGE_STEP: the loop of Integer#step tests the slot's kind (the words of MRBBC_IT_STEP1 and STEP2) and steps there;
# --no-iter-range-step leaves every step to the runtime (iter_int_step*.rb run the programs that leave that path).
if { [ -z "${MRBBC_LOWER_ONLY:-}" ] || [[ iter_int_step == $MRBBC_LOWER_ONLY ]]; } && [ "$VALUE" = "$POINTER" ] && [ -z "$RC_COUNTS" ]; then
  mrbc -o "$work/int_step.rite" "$dir/iter_int_step.rb" > /dev/null 2>&1
  int_step_count() { "$work/lower" --value="$VALUE" --pointer="$POINTER" "$@" "$work/int_step.rite" 2> /dev/null | grep -cE '\(eq (long|int) %[0-9]+ \(const (long|int) (31|33)\)\)'; }
  if [ "$(int_step_count)" -lt 2 ] || [ "$(int_step_count --no-iter-range-step)" != 0 ]; then
    echo "FAIL iter_int_step: Integer#step's loop does not step in the lowered code, or does with --no-iter-range-step"
    fail=1
  fi
fi

if [ "$fail" -ne 0 ]; then
  echo "mrbbc-lower: FAILED"
  exit 1
fi
label=; [ "$BACKEND" = c ] && label=", C backend"; [ "$TARGET" != host ] && label="$label, $TARGET under ${RUN##*/}"
echo "mrbbc-lower (value $VALUE$label): $n programs match mruby 4.0; $nr runtime errors match mruby; $ne programs refused (exit 3)"
