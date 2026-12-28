#!/usr/bin/env bash
# bc2cpp world: scripts/pathb-structure.rb, nfcxx's Path B structurizer (260 lines of mruby), compiled by bc2cpp as a closed
# world (the script-world build kind, bc2cpp/tools/script_world/) on the mruby fork of the pinned rpg-maker-clone
# (tests/bc2cpp/fetch.sh); the script, pathb-egraph.rb and pathb-ssa.rb, which it loads, are bundled into the one script
# the world takes (tests/bc2cpp/bundle_script.rb). The check: the first functions of every stage 2 golden and SSA case
# (tests/pathb-ir, tests/pathb-ssa/cases, tests/pathb-egraph/cases), converted by pathb-ssa.rb and optimized by
# pathb-egraph.rb on the host, one function to a file, structured; an empty file and a missing file; no arguments (an
# empty standard input). The sealed executable's stdout, stderr and exit status are byte-identical to the mruby
# interpreter's on the same script. Prints the best-of-N wall time of the interpreter, the compiled build and CRuby on the
# benchmark function, and the speedup of the compiled build.
#   PATHB_STRUCTURE_BENCH_SRC=file  the function to time (default the largest function of the inputs)
#   PATHB_BENCH_REPEAT=N         runs per runtime, best kept (default 3)
#   SCRIPT_WORLD_MIN_SPEEDUP=X   also fail when the compiled build is under X times the interpreter
#   BC2CPP_RPG_DIR=dir           an existing rpg-maker-clone checkout instead of the pinned one
# Needs Ruby 4.0 with the prism and rbs gems, rake, a C/C++ compiler, bison and make. Without them it prints a skip.
cd "$(dirname "$0")/../.."
root=$PWD
# The cases, one command line each (both backends: world_cases > FILE). A line starting with ! is an uncaught exception.
world_cases() {
  # The runner gives every case an empty stdin.
  in=build/bc2cpp/pathb_structure_in
  rm -rf "$in"; mkdir -p "$in"
  # One function to a file: the optimizer's output for the first four functions of each module.
  # The pathb-ssa.rb runs on every core (tests/bc2cpp/mrbbc_harness.rb), then the optimizer in this process, in order.
  "${RUBY:-ruby}" -e '
    require "./scripts/pathb-egraph"
    require "./tests/bc2cpp/mrbbc_harness"
    dir = ARGV.shift
    env, ruby = ScriptWorldReferenceRuby.command(yjit: false)
    ssas = MrbbcHarness.map(ARGV) { |ir| IO.popen(env, [*ruby, "scripts/pathb-ssa.rb", ir], err: File::NULL, &:read) }
    ARGV.zip(ssas).each do |ir, ssa|
      next if ssa.nil? || ssa.empty?
      read_forms(ssa).select { |f| head(f) == "ssa-function" }.first(4).each_with_index do |f, i|
        out, = PathbEgraph.optimize_fn(PathbEgraph.parse_fn(f))
        File.write(File.join(dir, "#{File.basename(ir, ".ir")}.#{i}.ssa"), PathbEgraph.render(out) + "\n")
      end
    end' "$in" $(find tests/pathb-ir tests/pathb-ssa/cases tests/pathb-egraph/cases -maxdepth 1 -name '*.ir' | LC_ALL=C sort) ||
    { echo "FAIL bc2cpp pathb-structure: making the inputs failed"; exit 1; }
  : > "$in/empty.ssa"
  for f in $(find "$in" -name '*.ssa' | LC_ALL=C sort); do echo "$f"; done
  echo "$in/no_such_file.ssa"                        # a missing file: the message, status 1
  echo "-"                                           # standard input, empty here: the usage line, status 1
}
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "FAIL mrbbc pathb_structure: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 1; }
"$ruby_bin" tests/bc2cpp/bundle_script.rb build/bc2cpp/pathb-structure.bundle.rb scripts/pathb-structure.rb scripts/pathb-ssa.rb scripts/pathb-egraph.rb ||
  { echo "FAIL mrbbc pathb_structure: bundling failed"; exit 1; }
cases=build/bc2cpp/pathb_structure.mrbbc.cases
RUBY=$ruby_bin world_cases > "$cases" || { echo "FAIL mrbbc pathb_structure: making the cases failed"; exit 1; }
"$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --jobs "${SCRIPT_WORLD_JOBS:-0}" --script build/bc2cpp/pathb-structure.bundle.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
  --bench "$(ls -S build/bc2cpp/pathb_structure_in/*.ssa | head -1)" --bench-status 0 --repeat 1 --chdir "$root" || { echo "FAIL mrbbc pathb_structure: the cases differ"; exit 1; }
echo "PASS mrbbc pathb_structure"
