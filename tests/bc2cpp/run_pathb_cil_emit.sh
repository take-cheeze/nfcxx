#!/usr/bin/env bash
# bc2cpp world: scripts/pathb-cil-emit.rb, nfcxx's Path B IR to CIL fragment emitter (the mruby port of the Python original),
# compiled by bc2cpp as a closed world (the script-world build kind, bc2cpp/tools/script_world/) on the mruby fork of the
# pinned rpg-maker-clone (tests/bc2cpp/fetch.sh). The check: every IR of tests/pathb-ir (and its borrow/ directory), the
# hand-written refusal and error IR of tests/mruby/pathb-cil-edge, the usage and missing-file paths and the IR from stdin.
# The fragment is written to /dev/stdout, so the sealed executable's stdout (the fragment), stderr and exit status are
# byte-identical to the mruby interpreter's on the same script.
#   PATHB_CIL_BENCH_IR=file      the IR to time (default tests/pathb-ir/vla_bounds.ir: the large IR the emitter refuses)
#   PATHB_BENCH_REPEAT=N         runs per runtime, best kept (default 3)
#   SCRIPT_WORLD_MIN_SPEEDUP=X   also fail when the compiled build is under X times the interpreter
#   BC2CPP_RPG_DIR=dir           an existing rpg-maker-clone checkout instead of the pinned one
# Needs Ruby 4.0 with the prism and rbs gems, rake, a C/C++ compiler, bison and make. Without them it prints a skip.
cd "$(dirname "$0")/../.."
root=$PWD
# The cases, one command line each (both backends). The runner gives every case an empty stdin.
world_cases() {
  for ir in $(find tests/pathb-ir tests/mruby/pathb-cil-edge -name '*.ir' | LC_ALL=C sort); do
    echo "$ir /dev/stdout"
  done
  echo "-  /dev/stdout"                                  # the IR from stdin (empty here), explicitly
  echo "tests/pathb-ir/asm_barrier.ir"                    # no output path: an IndexError, status 1
  echo "tests/pathb-ir/no_such_file.ir /dev/stdout"       # a missing file: an error, status 1
}
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "FAIL mrbbc pathb_cil_emit: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 1; }
mkdir -p build/bc2cpp
cases=build/bc2cpp/pathb_cil_emit.mrbbc.cases
RUBY=$ruby_bin world_cases > "$cases"
"$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --jobs "${SCRIPT_WORLD_JOBS:-0}" --script scripts/pathb-cil-emit.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
  --bench "tests/pathb-ir/vla_bounds.ir /dev/stdout" --repeat 1 --chdir "$root" || { echo "FAIL mrbbc pathb_cil_emit: the cases differ"; exit 1; }
echo "PASS mrbbc pathb_cil_emit"
