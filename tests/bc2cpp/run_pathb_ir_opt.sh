#!/usr/bin/env bash
# bc2cpp world: scripts/pathb-ir-opt.rb, nfcxx's IR-to-IR optimizer (the inliner, scalar replacement and unrolling), compiled
# by bc2cpp as a closed world (the script-world build kind, bc2cpp/tools/script_world/) on the mruby fork of the pinned
# rpg-maker-clone (tests/bc2cpp/fetch.sh). The check: every IR of tests/pathb-ir-opt with the inliner and with the inliner
# and scalar replacement, the usage and error paths, and an uncaught exception. The sealed executable's stdout, stderr and
# exit status are byte-identical to the mruby interpreter's on the same script (an uncaught exception compares its report
# without the backtrace). The script runs no forked workers in the closed build (--jobs=N changes nothing).
# Prints the best-of-N wall time of the interpreter, the compiled build and CRuby on the benchmark IR, and the speedup of the
# compiled build.
#   PATHB_IR_OPT_BENCH_IR=file   the IR to time (default tests/pathb-ir-opt/helper.ir: the 3.4 MB eh_libstdcxx_throw.ir is too slow under the pass to time)
#   PATHB_BENCH_REPEAT=N         runs per runtime, best kept (default 3)
#   SCRIPT_WORLD_MIN_SPEEDUP=X   also fail when the compiled build is under X times the interpreter
#   BC2CPP_RPG_DIR=dir           an existing rpg-maker-clone checkout instead of the pinned one
# Needs Ruby 4.0 with the prism and rbs gems, rake, a C/C++ compiler, bison and make. Without them it prints a skip.
cd "$(dirname "$0")/../.."
root=$PWD
# The cases, one command line each (both backends: world_cases > FILE). A line starting with ! is an uncaught exception.
world_cases() {
  # The cases, one command line each. The runner gives every case an empty stdin.
    for ir in $(find tests/pathb-ir-opt -name '*.ir' | LC_ALL=C sort); do
      echo "--inline $ir"
      echo "--inline --sroa $ir"
    done
    echo "--bogus tests/pathb-ir-opt/helper_inline.golden.ir"  # the usage line, status 1
    echo "--inline"                                              # no file: the runner's empty stdin
    echo "--inline -"                                            # stdin, explicitly
    echo "!tests/pathb-ir-opt/no_such_file.ir"                   # an uncaught exception: the report without its backtrace
}
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "FAIL mrbbc pathb_ir_opt: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 1; }
mkdir -p build/bc2cpp
cases=build/bc2cpp/pathb_ir_opt.mrbbc.cases
RUBY=$ruby_bin world_cases > "$cases"
"$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --jobs "${SCRIPT_WORLD_JOBS:-0}" --script scripts/pathb-ir-opt.rb \
  --tail 'unless $pathb_ir_opt_lib\n  rc = main(ARGV)\n  exit(rc) if rc != 0\nend\n' --entry 'main(ARGV)' --cases "$cases" \
  --bench "--inline --sroa tests/pathb-ir-opt/helper.ir" --bench-status 0 --repeat 1 --chdir "$root" || { echo "FAIL mrbbc pathb_ir_opt: the cases differ"; exit 1; }
echo "PASS mrbbc pathb_ir_opt"
