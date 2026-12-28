#!/usr/bin/env bash
# bc2cpp world: scripts/pathb-ssa.rb, nfcxx's Path B SSA converter (1.3K lines of mruby), compiled by bc2cpp as a closed
# world (the script-world build kind, bc2cpp/tools/script_world/) on the mruby fork of the pinned rpg-maker-clone
# (tests/bc2cpp/fetch.sh). The check: every stage 2 golden (tests/pathb-ir) and SSA case (tests/pathb-ssa/cases) with
# --check, the golden cases run with their --run arguments (tests/pathb-ssa/cases/*.args), the converted print of a
# sample, the usage and missing-file paths, and an uncaught exception. The sealed executable's stdout, stderr and exit
# status are byte-identical to the mruby interpreter's on the same script (an uncaught exception compares its report
# without the backtrace: compiled code has no line table). Prints the best-of-N wall time of the interpreter, the compiled
# build and CRuby on the benchmark IR, and the speedup of the compiled build.
#   PATHB_SSA_BENCH_IR=file      the IR to time (default tests/pathb-ir/eh_libstdcxx_throw.ir, 3.4 MB)
#   PATHB_BENCH_REPEAT=N         runs per runtime, best kept (default 3)
#   SCRIPT_WORLD_MIN_SPEEDUP=X   also fail when the compiled build is under X times the interpreter
#   BC2CPP_RPG_DIR=dir           an existing rpg-maker-clone checkout instead of the pinned one
# Needs Ruby 4.0 with the prism and rbs gems, rake, a C/C++ compiler, bison and make. Without them it prints a skip.
cd "$(dirname "$0")/../.."
root=$PWD
# The cases, one command line each (both backends). The runner gives every case an empty stdin.
world_cases() {
  for ir in $(find tests/pathb-ir tests/pathb-ssa/cases -maxdepth 1 -name '*.ir' | LC_ALL=C sort); do
    echo "--check $ir"
  done
  for ir in $(find tests/pathb-ssa/cases -maxdepth 1 -name '*.ir' | LC_ALL=C sort); do
    a=${ir%.ir}.args
    [ -f "$a" ] || continue
    while read -r line; do
      [ -z "$line" ] && continue
      inp=${line%%=>*}
      echo "--run $inp $ir"
    done < "$a"
  done
  for ir in $(find tests/pathb-ir -maxdepth 1 -name '*.ir' | LC_ALL=C sort | head -20); do
    echo "$ir"
  done
  echo "tests/pathb-ssa/cases/addr_taken.ir"
  echo "--bogus tests/pathb-ir/abi_struct.ir"          # an unknown flag is not a mode: the last argument is still read as the file
  echo "--check"                                       # no file: the usage line, status 1
  echo "!tests/pathb-ir/no_such_file.ir"               # an uncaught exception: the report without its backtrace
}
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "FAIL mrbbc pathb_ssa: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 1; }
mkdir -p build/bc2cpp
cases=build/bc2cpp/pathb_ssa.mrbbc.cases
RUBY=$ruby_bin world_cases > "$cases"
"$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --jobs "${SCRIPT_WORLD_JOBS:-0}" --script scripts/pathb-ssa.rb \
  --tail 'if $0 == __FILE__\n  rc = main(ARGV)\n  exit(rc) if rc != 0\nend\n' --entry 'main(ARGV)' --cases "$cases" \
  --bench "--check tests/pathb-ir/vla_bounds.ir" --repeat 1 --chdir "$root" || { echo "FAIL mrbbc pathb_ssa: the cases differ"; exit 1; }
echo "PASS mrbbc pathb_ssa"
