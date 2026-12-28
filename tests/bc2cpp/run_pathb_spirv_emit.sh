#!/usr/bin/env bash
# bc2cpp world: scripts/pathb-spirv-emit.rb, nfcxx's Path B IR to SPIR-V binary emitter, compiled by bc2cpp as a closed world (the script-world build kind,
# bc2cpp/tools/script_world/) on the mruby fork of the pinned rpg-maker-clone (tests/bc2cpp/fetch.sh). The check: for every
# IR under tests/ (each run plain, from the repository root), plus the usage, stdin and missing-file paths, the sealed
# executable's stdout, stderr and exit status are byte-identical to the mruby interpreter's on the same script (an
# uncaught exception, the one case with a backtrace, compares its report without it: compiled code has no line table).
# Prints the best-of-N wall time of the interpreter, the compiled build and CRuby on the benchmark IR, and the speedup of
# the compiled build.
#   PATHB_SPIRV_BENCH_IR=file    the IR to time (default tests/bc2cpp/spirv/loop_entry.ir, a small entry that emits; the
#                                repository has no larger IR with a kernel entry, so the timing is mostly process startup)
#   PATHB_BENCH_REPEAT=N         runs per runtime, best kept (default 3)
#   SCRIPT_WORLD_MIN_SPEEDUP=X   also fail when the compiled build is under X times the interpreter
#   BC2CPP_RPG_DIR=dir           an existing rpg-maker-clone checkout instead of the pinned one
# Needs Ruby 4.0 with the prism and rbs gems, rake, a C/C++ compiler, bison and make. Without them it prints a skip.
# The stack-block knob (BC2CPP_STACK_BLOCKS=0, see tests/bc2cpp/run_pathb_borrowck.sh and docs/notes/bc2cpp-migration.md)
# is not set: the default build is the one checked.
cd "$(dirname "$0")/../.."
root=$PWD
# The cases, one command line each (both backends: world_cases > FILE). A line starting with ! is an uncaught exception.
world_cases() {
  # The cases, one command line each. The runner feeds every case an empty stdin, so `-` reads an empty IR.
    for ir in $(find tests -name '*.ir' | LC_ALL=C sort); do
      echo "$ir"
    done
    # The repository has no IR with a SYCL kernel entry (the Path B front end makes those from SYCL sources), so the
    # emitting paths are exercised by tests/bc2cpp/spirv: three small entries, each with every option.
    for ir in $(find tests/bc2cpp/spirv -name '*.ir' | LC_ALL=C sort); do
      echo "--kernel-cl $ir"
      echo "--no-div-trap $ir"
      echo "--no-checks $ir"
      echo "--kernel-cl --no-checks --no-div-trap $ir"
      echo "--manifest=build/bc2cpp/pathb_spirv_emit.man $ir"
    done
    echo "--help"                                       # the usage line: an unknown option
    echo "--"                                           # the usage line again (an empty option name)
    echo "-"                                            # stdin, empty here
    echo "!tests/gpu/device/no_such_file.ir"            # an uncaught exception: the report without its backtrace
}
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "FAIL mrbbc pathb_spirv_emit: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 1; }
mkdir -p build/bc2cpp
cases=build/bc2cpp/pathb_spirv_emit.mrbbc.cases
RUBY=$ruby_bin world_cases > "$cases"
"$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --jobs "${SCRIPT_WORLD_JOBS:-0}" --script scripts/pathb-spirv-emit.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
  --bench "tests/bc2cpp/spirv/loop_entry.ir" --bench-status 0 --repeat 1 --chdir "$root" || { echo "FAIL mrbbc pathb_spirv_emit: the cases differ"; exit 1; }
echo "PASS mrbbc pathb_spirv_emit"
