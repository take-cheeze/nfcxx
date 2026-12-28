#!/usr/bin/env bash
# bc2cpp world: scripts/pathb-qbe-emit.rb, nfcxx's Path B IR to QBE IL emitter (3.5K lines of mruby), compiled by
# bc2cpp as a closed world (the script-world build kind, bc2cpp/tools/script_world/) on the mruby fork of the
# pinned rpg-maker-clone (tests/bc2cpp/fetch.sh). The check: for every IR of tests/pathb-ir and tests/mruby/pathb-edge, plain
# and with --safe and --no-prune, plus the usage and error paths, the sealed executable's stdout, stderr and exit
# status are byte-identical to the mruby interpreter's on the unmodified script (an uncaught exception, the one case
# with a backtrace, compares its report without it: compiled code has no line table). Prints the best-of-N wall time of the
# interpreter, the compiled build and CRuby on the largest IR, and the speedup of the compiled build.
#   PATHB_BENCH_IR=file     the IR to time (default tests/pathb-ir/eh_libstdcxx_throw.ir, 3.4 MB)
#   PATHB_BENCH_REPEAT=N    runs per runtime, best kept (default 3)
#   SCRIPT_WORLD_MIN_SPEEDUP=X   also fail when the compiled build is under X times the interpreter
#   BC2CPP_RPG_DIR=dir      an existing rpg-maker-clone checkout instead of the pinned one
# Needs Ruby 4.0 with the prism and rbs gems, rake, a C/C++ compiler, bison and make. Without them it prints a skip.
cd "$(dirname "$0")/../.."
root=$PWD
# The cases, one command line each (both backends: world_cases > FILE): every IR plain, with --safe and with --no-prune; the
# usage and error paths. A line starting with ! is an uncaught exception.
world_cases() {
  for ir in tests/pathb-ir/*.ir tests/mruby/pathb-edge/*.ir; do
    echo "$ir"; echo "--safe $ir"; echo "--no-prune $ir"
  done
  echo "--long-double=trap tests/pathb-ir/abi_struct.ir"
  echo "tests/pathb-ir/abi_struct.ir tests/pathb-ir/abi_struct.ir"
  echo "!tests/pathb-ir/no_such_file.ir" # an uncaught exception: the report without its backtrace
  echo "--append-weak only_one_argument"
  echo "-"
}
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "FAIL mrbbc pathb_qbe_emit: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 1; }
mkdir -p build/bc2cpp
cases=build/bc2cpp/pathb_qbe_emit.mrbbc.cases
RUBY=$ruby_bin world_cases > "$cases"
"$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --jobs "${SCRIPT_WORLD_JOBS:-0}" --script scripts/pathb-qbe-emit.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
  --bench "tests/pathb-ir/eh_libstdcxx_throw.ir" --bench-status 0 --repeat 1 --chdir "$root" || { echo "FAIL mrbbc pathb_qbe_emit: the cases differ"; exit 1; }
echo "PASS mrbbc pathb_qbe_emit"
