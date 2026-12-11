#!/usr/bin/env bash
# bc2cpp world: scripts/pathb-ssa-structurize.rb, nfcxx's SSA to structured IR pass (docs/notes/pathb-structurize.md),
# compiled by bc2cpp as a closed world (the script-world build kind, bc2cpp/tools/script_world/) on the mruby fork of the
# pinned rpg-maker-clone (tests/bc2cpp/fetch.sh). The inputs are the SSA text that scripts/pathb-ssa.rb writes (CRuby, as
# the pipeline does) for the IR of tests/pathb-ir and tests/gpu/device; the cases are each of them with the default
# options and with --verbose, the stdin and missing-file paths, and a malformed SSA text. The sealed executable's stdout,
# stderr and exit status are byte-identical to the mruby interpreter's on the same script.
# Prints the best-of-N wall time of the interpreter, the compiled build and CRuby on the benchmark input, and the speedup
# of the compiled build.
#   PATHB_SSA_STRUCTURIZE_BENCH=file   the SSA to time (default: the largest generated one)
#   PATHB_BENCH_REPEAT=N         runs per runtime, best kept (default 3)
#   SCRIPT_WORLD_MIN_SPEEDUP=X   also fail when the compiled build is under X times the interpreter
#   BC2CPP_RPG_DIR=dir           an existing rpg-maker-clone checkout instead of the pinned one
# Needs Ruby 4.0 with the prism and rbs gems, rake, a C/C++ compiler, bison and make. Without them it prints a skip.
cd "$(dirname "$0")/../.."
root=$PWD
# The cases, one command line each (both backends). The runner gives every case an empty stdin.
world_cases() {
  # The SSA inputs, from the IR of the repository (the unmodified pathb-ssa.rb under CRuby; an IR it cannot convert has none).
  ssa=build/bc2cpp/pathb_ssa_structurize
  rm -rf "$ssa"; mkdir -p "$ssa"
  "${RUBY:-ruby}" tests/bc2cpp/pathb_ssa_inputs.rb convert "$ssa" \
    $(find tests/pathb-ir tests/gpu/device -maxdepth 1 -name '*.ir' | LC_ALL=C sort) || return 1 # on every core
  printf '(' > "$ssa/malformed_open.ssa"                       # an unbalanced "(": malformed SSA (status 1)
  printf '(ssa-function' > "$ssa/malformed_trunc.ssa"           # a form that never closes (status 1)
  : > "$ssa/empty.ssa"                                          # no forms: nothing written
  for f in $(find "$ssa" -name '*.ssa' | LC_ALL=C sort); do
    echo "$f"
  done
  for f in $(find "$ssa" -name '*.ssa' | LC_ALL=C sort | head -20); do
    echo "--verbose $f"
  done
  echo "-"                                    # stdin (empty): no forms
  echo "--verbose -"
  echo "$ssa/no_such_file.ssa"                # a missing file: main reports it (status 1)
}
# The native route (tests/bc2cpp/run_worlds.rb): the script is the program, compiled by mrbbc, and the same
# cases are compared with CRuby on it. It needs no world checkout or rake.
if [ "${SCRIPT_WORLD_BACKEND:-mrbbc}" = mrbbc ]; then
  ruby_bin=${BC2CPP_RUBY:-ruby}
  "$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
    { echo "FAIL mrbbc pathb_ssa_structurize: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 1; }
  mkdir -p build/bc2cpp
  cases=build/bc2cpp/pathb_ssa_structurize.mrbbc.cases
  RUBY=$ruby_bin world_cases > "$cases" || { echo "FAIL mrbbc pathb_ssa_structurize: making the cases failed"; exit 1; }
  "$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --jobs "${SCRIPT_WORLD_JOBS:-0}" --script scripts/pathb-ssa-structurize.rb \
    --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
    --bench "$(ls -S "$ssa"/*.ssa | head -1)" --repeat 1 --chdir "$root" || { echo "FAIL mrbbc pathb_ssa_structurize: the cases differ"; exit 1; }
  echo "PASS mrbbc pathb_ssa_structurize"
  exit 0
fi
. tests/bc2cpp/fetch.sh
command -v ruby >/dev/null || { echo "SKIP bc2cpp pathb-ssa-structurize: ruby not installed"; exit 0; }
ruby -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "SKIP bc2cpp pathb-ssa-structurize: needs Ruby 4.0, have $(ruby -e 'print RUBY_VERSION')"; exit 0; }
ruby -e 'require "prism"; require "rbs"' 2>/dev/null || { echo "SKIP bc2cpp pathb-ssa-structurize: the prism and rbs gems are missing"; exit 0; }
command -v rake >/dev/null || { echo "SKIP bc2cpp pathb-ssa-structurize: rake not installed"; exit 0; }

bc2cpp_fetch; status=$?
[ "$status" = 2 ] && exit 0 # a fetch failure is a network fault, not a result (fetch.sh printed why)
[ "$status" = 0 ] || exit 1
echo "bc2cpp: this tree, world rpg-maker-clone $(git -C "$bc2cpp_root" rev-parse --short HEAD), mruby fork $(git -C "$bc2cpp_root/3rd/mruby" rev-parse --short HEAD)"
tree=$root/bc2cpp
export BC2CPP_TREE_ROOT=$tree BC2CPP_WORLD_ROOT=$bc2cpp_root

mkdir -p build/bc2cpp
jobs=$(nproc 2>/dev/null || echo 4)
# The world's host mrbc, from the optcarrot probe's build config (as run_optcarrot.sh does).
(cd "$bc2cpp_root/3rd/mruby" && env -u LD MRUBY_CONFIG="$tree/tools/optcarrot_probe/mruby_build_config.rb" \
  rake -j"$jobs") > build/bc2cpp/mrbc.log 2>&1 ||
  { tail -20 build/bc2cpp/mrbc.log; echo "FAIL bc2cpp pathb-ssa-structurize: building the probe mrbc failed"; exit 1; }

cases=build/bc2cpp/pathb_ssa_structurize.cases
world_cases > "$cases" || { echo "FAIL bc2cpp pathb-ssa-structurize: making the cases failed"; exit 1; }

log=build/bc2cpp/pathb_ssa_structurize.log
bench=${PATHB_SSA_STRUCTURIZE_BENCH:-$(ls -S "$ssa"/*.ssa | head -1)}
(env -u LD ruby "$tree/tools/script_world/compiled_run.rb" --script scripts/pathb-ssa-structurize.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" --bench "$bench" \
  --repeat "${PATHB_BENCH_REPEAT:-3}" --bench-status 0 --chdir "$root") 2>&1 | tee "$log"
[ "${PIPESTATUS[0]}" = 0 ] || { echo "FAIL bc2cpp pathb-ssa-structurize: the runner failed"; exit 1; }
grep -q -E '^cases: ([0-9]+)/\1 ' "$log" || { echo "FAIL bc2cpp pathb-ssa-structurize: the cases differ"; exit 1; }

speedup=$(sed -nE 's/^bc2cpp speedup over the mruby interpreter: ([0-9.]+)x.*/\1/p' "$log" | head -1)
if [ -n "$speedup" ]; then
  echo "bc2cpp pathb-ssa-structurize: compiled over interpreted mruby: ${speedup}x"
  [ -n "${GITHUB_STEP_SUMMARY:-}" ] && {
    echo "pathb-ssa-structurize.rb, $bench: compiled over interpreted mruby **${speedup}x**"
    sed -nE '/^(mruby|CRuby)/p' "$log" | sed 's/^/- /'
  } >> "$GITHUB_STEP_SUMMARY"
  if [ -n "${SCRIPT_WORLD_MIN_SPEEDUP:-}" ] &&
     awk -v s="$speedup" -v m="$SCRIPT_WORLD_MIN_SPEEDUP" 'BEGIN { exit !(s < m) }'; then
    echo "FAIL bc2cpp pathb-ssa-structurize: speedup ${speedup}x is under SCRIPT_WORLD_MIN_SPEEDUP=${SCRIPT_WORLD_MIN_SPEEDUP}"; exit 1
  fi
fi
echo "PASS bc2cpp pathb-ssa-structurize"
