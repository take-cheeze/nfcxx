#!/usr/bin/env bash
# bc2cpp world: scripts/pathb-wgsl-emit.rb, nfcxx's Path B IR to WGSL emitter (1.7K lines of mruby), compiled by bc2cpp as
# a closed world (the script-world build kind, bc2cpp/tools/script_world/) on the mruby fork of the pinned rpg-maker-clone
# (tests/bc2cpp/fetch.sh). The check: for every IR of tests/pathb-ir, the device kernel IR of tests/gpu/sycl, the refused
# and malformed IR of tests/pathb-ir-opt and tests/mruby/pathb-*-edge, plus the usage and error paths, the sealed
# executable's stdout, stderr and exit status are byte-identical to the mruby interpreter's on the same script (an
# uncaught exception, the one case with a backtrace, compares its report without it: compiled code has no line table).
# Prints the best-of-N wall time of the interpreter, the compiled build and CRuby on the benchmark IR, and the speedup of
# the compiled build.
#   PATHB_WGSL_BENCH_IR=file     the IR to time (default tests/pathb-ir/eh_libstdcxx_throw.ir, 3.4 MB: the largest IR the
#                                emitter accepts; it has no SYCL kernel, so the timing measures the parse)
#   PATHB_BENCH_REPEAT=N         runs per runtime, best kept (default 3)
#   SCRIPT_WORLD_MIN_SPEEDUP=X   also fail when the compiled build is under X times the interpreter
#   BC2CPP_RPG_DIR=dir           an existing rpg-maker-clone checkout instead of the pinned one
# Needs Ruby 4.0 with the prism and rbs gems, rake, a C/C++ compiler, bison and make. Without them it prints a skip.
# The frame-local block knob (BC2CPP_STACK_BLOCKS, docs/notes/bc2cpp-migration.md) is left at its default here: the
# world's cases show no divergence without it.
cd "$(dirname "$0")/../.."
root=$PWD
# The cases, one command line each (both backends: world_cases > FILE). A line starting with ! is an uncaught exception.
world_cases() {
  # The cases, one command line each. The runner gives every case an empty stdin.
  manifest=build/bc2cpp/pathb_wgsl_emit.man # written by the cases with --manifest (the runner compares only the streams and status)
  device=tests/gpu/sycl/vecadd_device.ir    # the one device kernel IR in the repo: WGSL out, with a manifest
    for ir in $(find tests/pathb-ir -maxdepth 1 -name '*.ir' | LC_ALL=C sort); do
      echo "$ir"
    done
    echo "$device"
    echo "--narrow-i64 $device"
    echo "--manifest=$manifest $device"
    echo "--narrow-i64 --manifest=$manifest $device"
    echo "--manifest=$manifest tests/pathb-ir-opt/prune.ir" # a refusal (status 3) after the manifest path is set
    echo "tests/pathb-ir-opt/prune.ir"                     # refused: address of function fp_target
    for ir in $(find tests/mruby/pathb-edge tests/mruby/pathb-cil-edge -name '*.ir' | LC_ALL=C sort); do
      echo "$ir" # malformed IR: each one an error (status 1)
    done
    echo "--narrow-i64"                                    # no file: the runner's empty stdin
    echo "-"                                               # stdin, explicitly
    echo "--bogus $device"                                 # the usage line, status 1
    echo "--manifest $device"                              # --manifest without =: the usage line
    echo "!tests/pathb-ir/no_such_file.ir"                 # an uncaught exception: the report without its backtrace
    echo "!--manifest= $device"                            # an empty manifest path: File.open("") raises
}
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "FAIL mrbbc pathb_wgsl_emit: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 1; }
mkdir -p build/bc2cpp
cases=build/bc2cpp/pathb_wgsl_emit.mrbbc.cases
RUBY=$ruby_bin world_cases > "$cases"
"$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --jobs "${SCRIPT_WORLD_JOBS:-0}" --script scripts/pathb-wgsl-emit.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
  --bench "tests/pathb-ir/eh_libstdcxx_throw.ir" --bench-status 0 --repeat 1 --chdir "$root" || { echo "FAIL mrbbc pathb_wgsl_emit: the cases differ"; exit 1; }
echo "PASS mrbbc pathb_wgsl_emit"
