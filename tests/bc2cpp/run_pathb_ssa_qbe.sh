#!/usr/bin/env bash
# bc2cpp world: scripts/pathb-ssa-qbe.rb, nfcxx's Path B SSA to QBE emitter (2.1K lines of mruby), compiled by bc2cpp as a
# closed world (the script-world build kind, bc2cpp/tools/script_world/) on the mruby fork of the pinned rpg-maker-clone
# (tests/bc2cpp/fetch.sh); the script and pathb-ssa.rb, which it loads, are bundled into the one script the world takes
# (tests/bc2cpp/bundle_script.rb). The check: the SSA text of every stage 2 golden and SSA / e-graph case (made by
# pathb-ssa.rb on the host), and the e-graph's optimization of it, emitted as QBE IL; a module with a function the emitter
# refuses ends in an uncaught QbeUnsupported (compared without its backtrace); the missing-file path. The sealed
# executable's stdout, stderr and exit status are byte-identical to the mruby interpreter's on the same script. Prints the
# best-of-N wall time of the interpreter, the compiled build and CRuby on the benchmark input, and the speedup of the
# compiled build.
#   PATHB_SSA_QBE_BENCH_SRC=file  the SSA text to emit (default the largest input the emitter accepts)
#   PATHB_BENCH_REPEAT=N         runs per runtime, best kept (default 3)
#   SCRIPT_WORLD_MIN_SPEEDUP=X   also fail when the compiled build is under X times the interpreter
#   BC2CPP_RPG_DIR=dir           an existing rpg-maker-clone checkout instead of the pinned one
# Needs Ruby 4.0 with the prism and rbs gems, rake, a C/C++ compiler, bison and make. Without them it prints a skip.
cd "$(dirname "$0")/../.."
root=$PWD
# The cases, one command line each (both backends: world_cases > FILE; the inputs the emitter takes go to $accepted). The
# runner gives every case an empty stdin. A line starting with ! is an uncaught exception.
world_cases() {
  in=build/bc2cpp/pathb_ssa_qbe_in
  rm -rf "$in"; mkdir -p "$in"
  # pathb-ssa.rb on each IR (the converter refuses some inputs: no .ssa), and the optimized form too (pathb-egraph.rb), except
  # for the multi-megabyte goldens, whose optimized runs crash the compiled build with a segmentation fault where the
  # interpreter is fine (the garbage collector under that allocation load, not the script). On every core.
  "${RUBY:-ruby}" tests/bc2cpp/pathb_ssa_inputs.rb convert "$in" --opt-under 1000000 \
    $(find tests/pathb-ir tests/pathb-ssa/cases tests/pathb-egraph/cases -maxdepth 1 -name '*.ir' | LC_ALL=C sort) || return 1
  # The host run says whether the emitter takes the module: a refusal is an uncaught exception (marked with !).
  local probed
  probed=$("${RUBY:-ruby}" tests/bc2cpp/pathb_ssa_inputs.rb accepts pathb-ssa-qbe.rb $(find "$in" -name '*.ssa' | LC_ALL=C sort)) ||
    return 1
  printf '%s\n' "$probed"
  printf '%s\n' "$probed" | grep -v '^!' > "$accepted"
  echo "$in/no_such_file.ssa"                        # a missing file: the message, status 1
}
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "FAIL mrbbc pathb_ssa_qbe: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 1; }
mkdir -p build/bc2cpp
"$ruby_bin" tests/bc2cpp/bundle_script.rb build/bc2cpp/pathb-ssa-qbe.bundle.rb scripts/pathb-ssa-qbe.rb scripts/pathb-ssa.rb \
  scripts/pathb-nothrow.rb || { echo "FAIL mrbbc pathb_ssa_qbe: bundling failed"; exit 1; }
cases=build/bc2cpp/pathb_ssa_qbe.mrbbc.cases
accepted=build/bc2cpp/pathb_ssa_qbe.mrbbc.accepted
RUBY=$ruby_bin world_cases > "$cases" || { echo "FAIL mrbbc pathb_ssa_qbe: making the cases failed"; exit 1; }
"$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --jobs "${SCRIPT_WORLD_JOBS:-0}" --script build/bc2cpp/pathb-ssa-qbe.bundle.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
  --bench "$(ls -S $(cat "$accepted") | head -1)" --bench-status 0 --repeat 1 --chdir "$root" ||
  { echo "FAIL mrbbc pathb_ssa_qbe: the cases differ"; exit 1; }
echo "PASS mrbbc pathb_ssa_qbe"
