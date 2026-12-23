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
# for an uncaught error, its last stderr line after the "file:line: " prefix) instead of the pinned mruby's run. It is for a
# program the pinned mruby build cannot run: that build has no send, public_send or instance_variable_get (mruby-metaprog
# is not in its gem set). Each .want is the pinned run of the same file with send and public_send rewritten to __send__ (the
# same result for a public method; send_splat, the splat forms, too), checked by hand where the rewrite does not apply. Two more kinds: a program whose
# value the runtime takes from CRuby where mruby differs or lacks the method (int_invert_big, each_object, to_enum_splat, sclass_ivar, sclass_body_vars, kernel_hash, format_keywords, lambda_block_return, send_own_method, global_aliases, hash_eql_keys, attr_const_names, key_error_class, exception_unraised_backtrace, array_min_by_count, splat_set, regexp_u_flag, ary_splice, format_more,
# float_to_s, module_function_mode, def_table_runs, def_rom_chain, builtins_qbe, sym_block_more, struct_inspect, pack_hex, respond_b, allocate_class, global_variables_defined, setmcnst_colon3, respond_object_methods, object_inspect_default, remove_const_value, visibility_method_defined, cmp_float_array, range_string, range_generic, module_eval_any_receiver, math_fns, math_two_args, regexp_match_at, sort_by_arrays,
# bool_ops_struct_keys, regex_block_forms, ary_fill, int_bitref, complex_ops, complex_palette, int_shift_floor, obj_opsend
# (its `1 + n` with an object whose coerce returns an N: CRuby's N, where the pinned mruby raises TypeError): CRuby's value;
# regex_block_forms is CRuby's run, whose $+ is the last group that matched; the pinned mruby has no Integer#[] and no
# Complex, its fill runs out of memory on a Range past the end, and its >> of a negative Bignum truncates toward zero; rterr/transpose_size, rterr/tr_range, rterr/fill_range and rterr/complex_not_real:
# CRuby's error, which mruby gives without the sizes or does not raise or have),
# a String inspect with a \xNN escape (CRuby's upper-case hex, otherwise the pinned mruby's run), and the Method objects
# (method_objects, method_objects_eq, rterr/method_undefined, rterr/method_arity, rterr/method_singleton_arity: CRuby's
# run, as the pinned build has no mruby-method gem; the NameError message is mruby-method's too). The closed world's own
# answers have a .want too: require_noop (a require is a no-op giving false), rterr/require_type, rterr/kernel_eval and
# rterr/kernel_eval_type (eval raises NotImplementedError; its TypeError is CRuby's), rterr/class_eval_string_self (a self
# call's class_eval of a String raises the same), rterr/file_binread_unhosted and rterr/process_unhosted
# (host I/O and child processes without the libuv runtime); optcarrot_core_more is CRuby's run (the pinned build has no Integer#[], String#sum or
# Hash#compare_by_identity). The case-mapping options (str_case_options and rterr/str_case_option_*: the pinned mruby's
# case mappings take no option) are CRuby's run and errors; rterr/str_case_option_unmapped is the closed world's
# NotImplementedError for a non-ASCII character it does not map, and rterr/str_case_option_frozen has the runtime's (mruby's)
# FrozenError text. fstring_literal_site and fstring_literal_compare are CRuby's runs (the pinned mruby ignores
# `# frozen_string_literal: true`; the runtime makes one frozen String per literal site, as CRuby does), and rterr/str_slice_after_mutation is the closed world's
# NotImplementedError for String#[start, length] of a non-ASCII String.
# time_utc_fields, time_strftime, time_arith, time_errors, time_local_invariants and rterr/time_* are CRuby's values and
# errors (the pinned mruby build has no Time; the runtime's is CRuby 4.0's); time_local_invariants prints only what holds in every TZ, so it passes whatever the TZ of the run.
# meta_alias_string_kept is CRuby's value (the pinned mruby has no private_class_method).
# ssa_build_runtime is CRuby's value (the pinned mruby's unpack("m0") is not strict, and its 2**70 is not an Integer).
# stop_iteration_bare and rescue_ensure_reraise are CRuby's result: the pinned mruby turns a bare raise in a rescue into
# RuntimeError. class_body_defined is CRuby's value: the pinned mruby's parser has no defined? of a constant.
# def_table_rows_changed is CRuby's run (the pinned mruby has no mruby-metaprog or mruby-method).
# private_constant, const_rom_chain, const_rom_objects, const_rom_strings, scoped_const_cache and rterr/private_constant_* are CRuby's run and errors (the pinned mruby has no private_constant);
# rterr/sclass_protected_call is the runtime's NoMethodError in mruby's wording (the pinned mruby does not check the
# visibility of a singleton method).
# sdef_send_cache is CRuby's run (the pinned mruby has no singleton_class).
# scoped_included_class is CRuby's run (mruby does not find a nested class of an included module through A::Name).
# visibility_protected_inside is mruby 4.1's and CRuby's value: a protected method is callable with an explicit receiver
# from a self that is a kind of its owner (the pinned mruby 4.0 refuses it).
# enum_multi_values and rterr/enum_multi_lambda are CRuby's run and error (mruby yields an each_with_index Enumerator's pair as
# two values to select and find too); proc_arity is CRuby's run (the pinned mruby lists a proc's required parameters as
# req and has no Method#parameters).
# class_block_return, rterr/class_block_return and hashcat_to_hash are CRuby's run: the pinned mruby ends a class body at a
# return in its block (CRuby raises LocalJumpError) and does not convert `**obj` with to_hash.
# define_method_super, define_method_block_param, define_method_yield, define_method_break, rterr/define_method_zsuper,
# class_new_block, struct_new_block and singleton_class_alias are CRuby's run and error: the pinned mruby has no
# define_singleton_method, Struct or singleton_class, passes no block to a define_method body's super, has no zsuper error,
# differs on block_given? and yield in a define_method body made in a method, and ignores a bare private in a Class.new block.
# data_define, module_new_block and class_eval_block are CRuby's run: the pinned mruby has no Data, ignores a bare private or
# module_function in a block, and has no class_exec. instance_exec_block, to_enum_each, setconst_block and
# singleton_class_calls are CRuby's run too: the pinned mruby has no instance_exec, class_exec or singleton_class, and its
# Enumerator is not lowered (to_enum's each gives the method's value in both). instance_exec_kw and rterr/instance_exec_kw_arity
# are CRuby's run and error too (instance_exec with keyword arguments), and so are singleton_class_prepend and
# rterr/singleton_class_prepend_class (the pinned mruby has no singleton_class).
# rterr/class_prepend_included is the closed world's NotImplementedError (a module prepended that the ancestors already
# have), and rterr/file_stat_unhosted the host's (File.stat without the libuv runtime).
# core_forms_more, rterr/ary_sample_negative and rterr/cvar_get_bad_name are CRuby's run and errors (the pinned mruby has no
# Array#sample or class_variable_get, and its rand(2.5) is a Float where CRuby's Kernel#rand truncates the limit).
# rescue_around_ensure and rescue_around_ensure_block are CRuby's run: the pinned mruby's $! is nil in a rescue clause whose
# error passed through an ensure clause, and a `next` that an ensure inside a rescue in a while loop holds ends its method with
# nil there (the rest of their values is the pinned mruby's too). sclass_class is CRuby's run: the
# pinned mruby has no Module#name (CRuby names a class of a singleton class "#<Class:0x...>::Name"; the test normalizes the address).
# file_path_methods and rterr/file_join_type, rterr/file_join_recursive, rterr/file_dirname_level and
# rterr/file_exists_removed are CRuby's value and errors (the pinned mruby has no File; the .want of an error message with a
# colon holds what follows its last ": ", as the comparison takes it); rterr/dir_glob_unhosted is the closed world's
# NotImplementedError (Dir needs the libuv runtime; tests/bc2cpp/mrbbc_uv.rb runs it hosted).
# clamp_values and rterr/clamp_* are CRuby's run and errors (the pinned mruby has no clamp); truncate_digits,
# keep_if_select_bang and exception_backtrace are CRuby's value (the pinned mruby's Float#truncate(2) of 0.29 is 0.28, its
# select! keeps the rejected elements when the block breaks, and its Exception#exception clone has no backtrace).
# catch_throw, exception_cause, reflect_cvar_methods, caller_locations, random_seeded, random_props, lazy_chains and
# rterr/throw_uncaught, rterr/raise_cause_*, rterr/cvar_get_*, rterr/const_set_name, rterr/remove_ivar_missing,
# rterr/caller_negative, rterr/random_rand_zero, rterr/sample_negative and rterr/lazy_take_negative are CRuby's run and
# errors: the pinned mruby has no catch, no Exception#cause, no mruby-metaprog, no caller, another generator than CRuby's
# MT19937 (random_seeded compares CRuby's seeded numbers; random_props only properties of unseeded ones) and no lazy;
# exception_cause and caller_locations print only properties that hold for CRuby's locations and the runtime's stand-in.
# uri_parse, uri_classes, uri_errors, uri_setters, uri_merge, uri_www_form and rterr/uri_invalid, rterr/uri_component and
# rterr/uri_relative_merge are CRuby's run and errors (CRuby's uri library; the pinned mruby has no URI); rterr/uri_ftp is
# the closed world's NotImplementedError for a URI of the ftp scheme.
# set_core, set_enum, mutex_monitor, eql_hash_keys, rterr/set_* and rterr/mutex_* are CRuby 4.0's run and errors (the
# pinned mruby has no Set, Mutex or Monitor, and its uniq and intersect? compare with ==); send0_more_preds is CRuby's
# value ([1].intersect?([1.0]) is false: CRuby compares by hash and eql?, the pinned mruby's by ==).
# set_time is CRuby's run (Times in a Set, uniq and Hash keys: equal instants hash and compare alike).
# str_affix_splat, kernel_conv_exception, respond_to_self, kernel_putc, rterr/str_squeeze_type, rterr/str_codepoints_invalid
# and rterr/kernel_putc_type are CRuby's run and errors (the pinned mruby has no Symbol#end_with? or exception: keyword,
# squeezes bytes, not characters, gives -1 for a broken byte of codepoints, writes a Symbol's first character with putc, and
# words its TypeError differently); refl_inherit, refl_main, refl_respond_to,
# visibility_attr and visibility_default are CRuby's value too: respond_to? without include_all is false for a private
# method (the pinned mruby counts it).
# obj_noescape_meta is CRuby's value (the pinned mruby has no send, public_send or instance_variable_get/set).
# string_new_binary is CRuby's value (String.new's ASCII-8BIT result and its encoding: and capacity: keywords).
# string_index_utf8_each_line is CRuby's value, printed as the driver prints bytes (the pinned mruby counts bytes).
# string_slice_bang_utf8 is CRuby's value, printed as the driver prints bytes (the pinned mruby counts bytes).
# NAME.flags next to a program holds more mrbbc_lower options for it (prune_uncalled*: --prune-uncalled);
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
QBE=${QBE:-$root/build/qbe/qbe}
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

if [ ! -x "$MRBC" ] || [ ! -x "$MRUBY" ] || { [ "$BACKEND" = qbe ] && [ ! -x "$QBE" ]; }; then
  echo "mrbbc-lower: skipped (needs mrbc at $MRBC, the mruby interpreter at $MRUBY and QBE at $QBE)"
  exit 77
fi

# The lowerer under test (build_lower.sh: -O1, warnings as errors; a build of the same sources is kept and copied), built
# in the background while the runtime, the nfcast-rb host and the programs' RITE are made; waited for before the programs.
"$dir/build_lower.sh" "$work/lower" &
lower_pid=$!
nfcast_pid=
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
  # shellcheck disable=SC2086
  $CC $TFLAGS -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE="$VALUE" $RT_CFLAGS -I"$onig_inc" -c -o "$work/mrbrt.o" "$rt/mrbrt.c" || exit 1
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

# build SRC NAME: the program binary in $work/NAME, or the failing step's message on stdout (status 1).
build() {
  local rb=$1 base=$2
  # precompiled (mrbc_rb_batch), or compiled here: a program the batch did not compile gets mrbc_rb's own run and message
  [ -s "$work/$base.rite" ] || mrbc -o "$work/$base.rite" "$rb" > /dev/null 2>&1 || { echo "mrbc refused the program"; return 1; }
  local flags=$LOWER_FLAGS
  [ -f "${rb%.rb}.flags" ] && flags="$flags $(cat "${rb%.rb}.flags")"
  # a moving collector (MRBBC_GC_MMTK) keeps no global that holds an object: the constant slots and closed constants are left out
  case "$RT_CFLAGS" in *MRBBC_GC_MMTK=1*) flags="$(printf '%s\n' "$flags" | sed -E 's/--(static-const|closed-consts)( |$)//g; s/--(static-const-only|closed-native|closed-host)=[^ ]*//g') --no-closed-consts --no-static-const" ;; esac
  # shellcheck disable=SC2086
  "$work/lower" --value="$VALUE" --pointer="$POINTER" $flags "$work/$base.rite" > "$work/$base.ir" 2> "$work/$base.err" \
    || { echo "lowering: $(cat "$work/$base.err")"; return 1; }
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
    $CC $TFLAGS -std=c99 -Wall -Wextra -Werror $C_CFLAGS -DMRBBC_VALUE="$VALUE" $RT_CFLAGS -I"$rt" -c -o "$work/$base.o" \
      "$work/$base.c" 2> "$work/$base.err" || { echo "cc: $(head -n 5 "$work/$base.err")"; return 1; }
    local rt_obj=$work/mrbrt.o rt_link=()
    [ -n "$onig_lib" ] && rt_link=("$onig_lib")
    if [ "$TARGET" = cortex-m4 ] && [ ! -f "${rb%.rb}.regexp" ]; then
      # the Wio's runtime, trimmed to this program (-DMRBBC_NO_REGEXP=1 and the builtin codes the program reaches, from
      # scripts/mrbbc-used-builtins.rb): no Onigmo in the link, so the flash holds the program and what it uses. A program
      # that makes a Regexp (NAME.regexp next to it) links the whole runtime instead.
      ruby "$root/scripts/mrbbc-used-builtins.rb" "$work/$base.ir" "$rt" > "$work/$base.used.h" 2> "$work/$base.err" \
        || { echo "used builtins: $(head -n 5 "$work/$base.err")"; return 1; }
      # shellcheck disable=SC2086
      $CC $TFLAGS -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE="$VALUE" $RT_CFLAGS -DMRBBC_NO_REGEXP=1 \
        -include "$work/$base.used.h" -I"$rt" -c -o "$work/$base.rt.o" "$rt/mrbrt.c" 2> "$work/$base.err" \
        || { echo "trimmed runtime: $(head -n 5 "$work/$base.err")"; return 1; }
      rt_obj=$work/$base.rt.o rt_link=()
    fi
    # shellcheck disable=SC2086
    $CC $TFLAGS $LFLAGS $RT_CFLAGS -o "$work/$base" "$work/$base.o" "$rt_obj" "$work/driver.o" "${rt_link[@]}" -lm $RT_LIBS \
      || { echo "link"; return 1; }
    return 0
  fi
  qbe_emit "$work/$base.ir" > "$work/$base.ssa" 2> "$work/$base.err" \
    || { echo "emitter: $(cat "$work/$base.err")"; return 1; }
  "$QBE" "$work/$base.ssa" > "$work/$base.s" 2> "$work/$base.err" || { echo "qbe: $(cat "$work/$base.err")"; return 1; }
  # shellcheck disable=SC2086
  cc $RT_CFLAGS -o "$work/$base" "$work/$base.s" "$work/mrbrt.o" "$work/driver.o" "$onig_lib" -lm $RT_LIBS || { echo "link"; return 1; }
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
  if ! report=$("$work/lower" --report-all "$work/$base.rite" 2> /dev/null) || [ -n "$report" ]; then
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
    want=$(cat "${rb%.rb}.want")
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
  "$work/lower" "$work/$base.rite" > "$work/$base.out" 2> "$work/$base.err"; status=$?
  if [ "$status" -ne 3 ] || ! grep -q '^refused: ' "$work/$base.err" || [ -s "$work/$base.out" ]; then
    printf 'FAIL %s: status %s, stderr [%s]\n' "$base" "$status" "$(head -n 1 "$work/$base.err")" > "$res"
    return 0
  fi
  "$work/lower" --report-all "$work/$base.rite" > "$work/$base.report" 2> /dev/null; status=$?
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
  for rb in "$dir"/*.rb "$wide_ok" "$wide_ext" "$wide_sym" "$wide_blob" "$wide_sdef" "$dir"/rterr/*.rb "$dir"/err/*.rb; do
    case $rb in
      "$dir"/rterr/*) base=rterr_$(basename "$rb" .rb) ;;
      "$dir"/err/*) base=err_$(basename "$rb" .rb) ;;
      *) base=$(basename "$rb" .rb) ;;
    esac
    [ -n "${MRBBC_LOWER_ONLY:-}" ] && case $base in $MRBBC_LOWER_ONLY) ;; *) continue ;; esac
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
[ -z "$nfcast_pid" ] || wait "$nfcast_pid" || exit 1

fail=0
n=0
val_res=()
for rb in "$dir"/*.rb "$wide_ok" "$wide_ext" "$wide_sym" "$wide_blob" "$wide_sdef"; do
  base=$(basename "$rb" .rb)
  [ -n "${MRBBC_LOWER_ONLY:-}" ] && case $base in $MRBBC_LOWER_ONLY) ;; *) continue ;; esac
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
  base=rterr_$(basename "$rb" .rb)
  [ -n "${MRBBC_LOWER_ONLY:-}" ] && case $base in $MRBBC_LOWER_ONLY) ;; *) continue ;; esac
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
  base=err_$(basename "$rb" .rb)
  [ -n "${MRBBC_LOWER_ONLY:-}" ] && case $base in $MRBBC_LOWER_ONLY) ;; *) continue ;; esac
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
# (mrbbc_getiv_s: @b is slot 1). MRBBC_LOWER_FLAGS="--no-ic --sym-ids" runs the programs in that form.
printf 'class C\n  def initialize; @a = :x; @b = 1; end\n  def f; @b + @b + @b; end\nend\nC.new.f\n' > "$work/symids.rb"
if "$MRBC" -o "$work/symids.rite" "$work/symids.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --sym-ids "$work/symids.rite" > "$work/symids.ir"; then
  if ! grep -q '&"mrbbc_getiv_i" %[0-9]* %[0-9]* (const int 1))' "$work/symids.ir" ||
    ! grep -q '&"mrbbc_ivl_static_k" %[0-9]* @"mrbbc_ivl0" (const long 2))' "$work/symids.ir" ||
    ! "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --sym-ids --ivar-slot-hints "$work/symids.rite" |
      grep -q '&"mrbbc_getiv_s" %[0-9]* %[0-9]* (const int 1) (const int 1))' ||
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
if "$MRBC" -o "$work/attr.rite" "$dir/ivar_attr_slots.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --sym-ids --ivar-slot-hints "$work/attr.rite" > "$work/attr.ir" &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --sym-ids "$work/attr.rite" > "$work/attr_plain.ir" &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --sym-ids --ivar-slot-hints --no-accessor-slot-hints "$work/attr.rite" > "$work/attr_noacc.ir"; then
  if ! grep -q '^  (eval (call void &"mrbbc_getiv_s" %0 %1 (const int [0-9]*) (const int [0-9]*)))$' "$work/attr.ir" ||
    ! grep -q '^  (eval (call void &"mrbbc_setiv_s" %1 (const int [0-9]*) %6 (const int [0-9]*)))$' "$work/attr.ir" ||
    grep -q '&"mrbbc_\(getiv\|setiv\)_s"' "$work/attr_plain.ir" ||
    grep -q '^  (eval (call void &"mrbbc_getiv_s" %0 %1 ' "$work/attr_noacc.ir"; then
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
if "$MRBC" -o "$work/ivmod.rite" "$dir/ivar_module_slots.rb" > /dev/null 2>&1 &&
  "$MRBC" -o "$work/ivmod_break.rite" "$dir/ivar_module_slots_break.rb" > /dev/null 2>&1; then
  static_dyn=$(ivar_dyn "$work/ivmod.rite") break_dyn=$(ivar_dyn "$work/ivmod_break.rite")
  static_s=$("$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --sym-ids --ivar-slot-hints "$work/ivmod.rite" 2> /dev/null |
    grep -c '&"mrbbc_\(getiv\|setiv\)_s"')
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
# the class words are one table (mrbbc_clsw)
printf 'class H\n  def name = "h"\nend\nclass U\n  def self.s(l) = l.each { |x| x.name }\n  def a(l) = l.each { |x| x.name }\n  def b(l) = l.each { |x| x.name }\nend\nl = [H.new, 1]\nU.new.a(l); U.new.b(l); U.s(l)\n' > "$work/guards_in.rb"
printf '# hot\nU#a/b0\nU.s\n' > "$work/guards_in.txt"
guards() { "$work/lower" --value="$VALUE" --pointer="$POINTER" "$@" "$work/guards_in.rite" 2> /dev/null | grep -c '&"mrbbc_obj_cls_word"'; }
if "$MRBC" -o "$work/guards_in.rite" "$work/guards_in.rb" > /dev/null 2>&1; then
  all=$(guards) some=$(guards "--recv-guards-in=$work/guards_in.txt") none=$(guards --no-recv-guards)
  if [ "$all $some $none" != "3 2 0" ] ||
    "$work/lower" --value="$VALUE" --pointer="$POINTER" "$work/guards_in.rite" 2> /dev/null | grep -q '"mrbbc_clsw[0-9]'; then
    echo "FAIL recv guards in: guarded sites [$all $some $none], expected 3 2 0 from one table of class words"
    fail=1
  fi
else
  echo "FAIL recv guards in: mrbc failed"
  fail=1
fi

if "$MRBC" -o "$work/direct_self.rite" "$dir/direct_self_definition.rb" > /dev/null 2>&1 &&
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
if "$MRBC" -o "$work/argv_reg.rite" "$work/argv_reg.rb" > /dev/null 2>&1 &&
  "$work/lower" --value="$VALUE" --pointer="$POINTER" --no-ic --shared-dispatch "$work/argv_reg.rite" > "$work/argv_reg.ir" &&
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
if "$MRBC" -o "$work/nb_found.rite" "$work/nb_found.rb" > /dev/null 2>&1 &&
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
if "$MRBC" -o "$work/enter4.rite" "$work/enter4.rb" > /dev/null 2>&1 &&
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

# A method's function takes the count and the keyword flag in one word (argc << 2 | kw): its fourth and last parameter, and
# a direct call passes the two as one constant.
printf 'class C\n  def f(a, b = 2) = a + b\n  def g = f(1) + f(1, 3)\nend\nC.new.g\n' > "$work/argckw.rb"
if "$MRBC" -o "$work/argckw.rite" "$work/argckw.rb" > /dev/null 2>&1 &&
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
if "$MRBC" -o "$work/dflag.rite" "$work/dflag.rb" > /dev/null 2>&1 &&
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

# --sym-ids: a def table's rows name their methods by symbol-table index (the info's two more bytes), with no table of
# name addresses (mrbbc_defn): the static run (DEF_ROM) has no names table.
printf 'class C\n  def a = 1\n  def b = 2\nend\nC.new.a + C.new.b\n' > "$work/defidx.rb"
if "$MRBC" -o "$work/defidx.rite" "$work/defidx.rb" > /dev/null 2>&1 &&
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
if "$MRBC" -o "$work/flat.rite" "$work/flat.rb" > /dev/null 2>&1 &&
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
if "$MRBC" -o "$work/sinit.rite" "$work/sinit.rb" > /dev/null 2>&1 &&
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
    "$MRBC" -o "$work/$name.rite" "$work/$name.rb" > /dev/null 2>&1 &&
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
  for form in caselit_sym caselit_mod caselit_top "caselit --no-ic" "caselit --module=100,100"; do
    # shellcheck disable=SC2086
    if ! caselit_ir $form | grep -q '&"mrbbc_regex_send'; then
      echo "FAIL case literal: $form does not call ==="
      fail=1
    fi
  done
fi

# --prune-uncalled leaves out the functions of the pruned bodies and their blocks (prune_uncalled: the 8 bodies and the
# blocks of unused_helper and top_dead); --prune-uncalled=strict prunes nothing where a send's name is computed.
# shellcheck disable=SC2086
prune_fns() {
  mrbc -o "$work/prune_$1.rite" "$2" > /dev/null 2>&1 &&
    "$work/lower" --value="$VALUE" $3 "$work/prune_$1.rite" 2> "$work/prune_$1.err" | grep -c '^(function "mrb_[mb][0-9]'
}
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

if [ "$fail" -ne 0 ]; then
  echo "mrbbc-lower: FAILED"
  exit 1
fi
label=; [ "$BACKEND" = c ] && label=", C backend"; [ "$TARGET" != host ] && label="$label, $TARGET under ${RUN##*/}"
echo "mrbbc-lower (value $VALUE$label): $n programs match mruby 4.0; $nr runtime errors match mruby; $ne programs refused (exit 3)"
