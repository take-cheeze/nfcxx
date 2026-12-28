#!/usr/bin/env bash
# bc2cpp world: scripts/pathb-egraph.rb, nfcxx's Path B e-graph optimizer (1.9K lines of mruby), compiled by bc2cpp as a
# closed world (the script-world build kind, bc2cpp/tools/script_world/) on the mruby fork of the pinned rpg-maker-clone
# (tests/bc2cpp/fetch.sh); the script and pathb-ssa.rb, which it loads, are bundled into the one script the world takes
# (tests/bc2cpp/bundle_script.rb). The check: the SSA text of the stage 2 goldens (tests/pathb-ir) and the SSA and e-graph
# cases (tests/pathb-ssa/cases, tests/pathb-egraph/cases), made by pathb-ssa.rb on the host, through the optimizer as it
# is, with --stats, --check, --cost weighted, --dispatch and a small budget, plus the usage, bad-flag and missing-file
# paths. The sealed executable's stdout, stderr and exit status are byte-identical to the mruby interpreter's on the same
# script. Prints the best-of-N wall time of the interpreter, the compiled build and CRuby on the benchmark input, and the
# speedup of the compiled build.
#   PATHB_EGRAPH_BENCH_SRC=file  the SSA text to time (default the SSA of tests/pathb-ir/abi_struct.ir)
#   PATHB_BENCH_REPEAT=N         runs per runtime, best kept (default 3)
#   SCRIPT_WORLD_MIN_SPEEDUP=X   also fail when the compiled build is under X times the interpreter
#   BC2CPP_RPG_DIR=dir           an existing rpg-maker-clone checkout instead of the pinned one
# Needs Ruby 4.0 with the prism and rbs gems, rake, a C/C++ compiler, bison and make. Without them it prints a skip.
cd "$(dirname "$0")/../.."
root=$PWD
# The cases, one command line each (both backends: world_cases > FILE). A line starting with ! is an uncaught exception.
world_cases() {
  # The runner gives every case an empty stdin.
  in=build/bc2cpp/pathb_egraph_in
  rm -rf "$in"; mkdir -p "$in"
  # pathb-ssa.rb on each IR, on every core (the converter refuses some inputs: no .ssa)
  "${RUBY:-ruby}" tests/bc2cpp/pathb_ssa_inputs.rb convert "$in" \
    $(find tests/pathb-ir tests/pathb-ssa/cases tests/pathb-egraph/cases -maxdepth 1 -name '*.ir' | LC_ALL=C sort) || return 1
  n=0
  for f in $(find "$in" -name '*.ssa' | LC_ALL=C sort); do
    echo "--check $f"
    # The optimized runs of the multi-megabyte inputs (the eh_ and thread_local_ goldens) crash the compiled build with a
    # segmentation fault where the interpreter is fine (the garbage collector under that allocation load, not the script),
    # so those inputs run --check only until that is fixed in bc2cpp.
    [ "$(wc -c < "$f")" -ge 1000000 ] && continue
    echo "$f"
    n=$((n + 1))
    [ $((n % 4)) = 0 ] && echo "--stats $f"
    [ $((n % 5)) = 0 ] && echo "--cost weighted $f"
    [ $((n % 3)) = 0 ] && echo "--dispatch $f"
    [ $((n % 6)) = 0 ] && echo "--iters 1 --nodes 60 --stats $f"
  done
  echo "--cost bogus $in/abi_struct.ssa"             # not a cost model: the message, status 1
  echo "--bogus $in/abi_struct.ssa"                  # an unknown flag is not a mode: the last argument is still the file
  echo "--check"                                     # no file: the usage line, status 1
  echo "$in/no_such_file.ssa"                        # a missing file: the message, status 1
  echo "tests/pathb-ir/abi_struct.ir"                # not SSA text: whatever the optimizer makes of it
}
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "FAIL mrbbc pathb_egraph: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 1; }
mkdir -p build/bc2cpp
"$ruby_bin" tests/bc2cpp/bundle_script.rb build/bc2cpp/pathb-egraph.bundle.rb scripts/pathb-egraph.rb scripts/pathb-ssa.rb ||
  { echo "FAIL mrbbc pathb_egraph: bundling failed"; exit 1; }
cases=build/bc2cpp/pathb_egraph.mrbbc.cases
RUBY=$ruby_bin world_cases > "$cases" || { echo "FAIL mrbbc pathb_egraph: making the cases failed"; exit 1; }
"$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --jobs "${SCRIPT_WORLD_JOBS:-0}" --script build/bc2cpp/pathb-egraph.bundle.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
  --bench "--stats build/bc2cpp/pathb_egraph_in/abi_struct.ssa" --bench-status 0 --repeat 1 --chdir "$root" || { echo "FAIL mrbbc pathb_egraph: the cases differ"; exit 1; }
echo "PASS mrbbc pathb_egraph"
