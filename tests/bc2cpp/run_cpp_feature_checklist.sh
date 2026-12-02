#!/usr/bin/env bash
# bc2cpp world: scripts/cpp-feature-checklist.rb, nfcxx's cpp-features checklist parser (pinned cpprefjp implementation-status.md to TSV), compiled by bc2cpp as a closed world (the script-world build kind,
# bc2cpp/tools/script_world/) on the mruby fork of the pinned rpg-maker-clone (tests/bc2cpp/fetch.sh). The check: a valid checklist with every row shape (linked page, paper reference, anchor, notes), each malformed-input error path, the usage and missing-file paths;
# The sealed executable's stdout, stderr and exit status are byte-identical to the mruby interpreter's on every case.
# Prints the best-of-N wall time of the interpreter, the compiled build and CRuby on the benchmark input, and the speedup
# of the compiled build.
#   CPP_FEATURE_CHECKLIST_BENCH=file   the benchmark input (default tests/bc2cpp/cpp_feature/checklist.md)
#   PATHB_BENCH_REPEAT=N         runs per runtime, best kept (default 3)
#   SCRIPT_WORLD_MIN_SPEEDUP=X   also fail when the compiled build is under X times the interpreter
#   BC2CPP_RPG_DIR=dir           an existing rpg-maker-clone checkout instead of the pinned one
# Needs Ruby 4.0 with the prism and rbs gems, rake, a C/C++ compiler, bison and make. Without them it prints a skip.
cd "$(dirname "$0")/../.."
root=$PWD
# The native route (tests/bc2cpp/run_worlds.rb --backend mrbbc): the script is the program, compiled by mrbbc, and the cases
# are compared with CRuby on it. It needs no world checkout or rake.
if [ "${SCRIPT_WORLD_BACKEND:-cpp}" = mrbbc ]; then
  ruby_bin=${BC2CPP_RUBY:-ruby}
  "$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
    { echo "FAIL mrbbc cpp_feature_checklist: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 1; }
  mkdir -p build/bc2cpp
  cases=build/bc2cpp/cpp_feature_checklist.mrbbc.cases
  c=tests/bc2cpp/cpp_feature
  {
    echo "$c/checklist.md"
    for f in duplicate empty malformed_row missing_paper unterminated missing_page no_standard tab_in_row; do
      echo "$c/$f.md"                                     # each one an error: a message on stderr, status 1
    done
    echo "--bogus $c/checklist.md"                        # the usage line, status 1
    echo "$c/checklist.md $c/checklist.md"                # two arguments: the usage line
    echo "$c/no_such_file.md"                             # a missing file: main reports it, status 1
  } > "$cases"
  "$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --backend mrbbc --script scripts/cpp-feature-checklist.rb \
    --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
    --bench "$c/checklist.md" --repeat 1 --chdir "$root" || { echo "FAIL mrbbc cpp_feature_checklist: the cases differ"; exit 1; }
  echo "PASS mrbbc cpp_feature_checklist"
  exit 0
fi
. tests/bc2cpp/fetch.sh
command -v ruby >/dev/null || { echo "SKIP bc2cpp cpp-feature-checklist: ruby not installed"; exit 0; }
ruby -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "SKIP bc2cpp cpp-feature-checklist: needs Ruby 4.0, have $(ruby -e 'print RUBY_VERSION')"; exit 0; }
ruby -e 'require "prism"; require "rbs"' 2>/dev/null || { echo "SKIP bc2cpp cpp-feature-checklist: the prism and rbs gems are missing"; exit 0; }
command -v rake >/dev/null || { echo "SKIP bc2cpp cpp-feature-checklist: rake not installed"; exit 0; }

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
  { tail -20 build/bc2cpp/mrbc.log; echo "FAIL bc2cpp cpp-feature-checklist: building the probe mrbc failed"; exit 1; }

# The cases, one command line each. A first word `<FILE` gives the run FILE as stdin (compiled_run.rb).
cases=build/bc2cpp/cpp_feature_checklist.cases
{
  echo "tests/bc2cpp/cpp_feature/checklist.md"
  for f in duplicate empty malformed_row missing_paper unterminated missing_page no_standard tab_in_row; do
    echo "tests/bc2cpp/cpp_feature/$f.md" # each one an error: a message on stderr, status 1
  done
  echo "--bogus tests/bc2cpp/cpp_feature/checklist.md"                  # the usage line, status 1
  echo "tests/bc2cpp/cpp_feature/checklist.md tests/bc2cpp/cpp_feature/checklist.md"        # two arguments: the usage line
  echo "tests/bc2cpp/cpp_feature/no_such_file.md"                       # a missing file: main reports it, status 1
} > "$cases"

log=build/bc2cpp/cpp_feature_checklist.log
bench=${CPP_FEATURE_CHECKLIST_BENCH:-tests/bc2cpp/cpp_feature/checklist.md}
(env -u LD ruby "$tree/tools/script_world/compiled_run.rb" --script scripts/cpp-feature-checklist.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" --bench "$bench" \
  --repeat "${PATHB_BENCH_REPEAT:-3}" --bench-status 0 --chdir "$root") 2>&1 | tee "$log"
[ "${PIPESTATUS[0]}" = 0 ] || { echo "FAIL bc2cpp cpp-feature-checklist: the runner failed"; exit 1; }
grep -q -E '^cases: ([0-9]+)/\1 ' "$log" || { echo "FAIL bc2cpp cpp-feature-checklist: the cases differ"; exit 1; }

speedup=$(sed -nE 's/^bc2cpp speedup over the mruby interpreter: ([0-9.]+)x.*/\1/p' "$log" | head -1)
if [ -n "$speedup" ]; then
  echo "bc2cpp cpp-feature-checklist: compiled over interpreted mruby: ${speedup}x"
  [ -n "${GITHUB_STEP_SUMMARY:-}" ] && {
    echo "cpp-feature-checklist.rb, $bench: compiled over interpreted mruby **${speedup}x**"
    sed -nE '/^(mruby|CRuby)/p' "$log" | sed 's/^/- /'
  } >> "$GITHUB_STEP_SUMMARY"
  if [ -n "${SCRIPT_WORLD_MIN_SPEEDUP:-}" ] &&
     awk -v s="$speedup" -v m="$SCRIPT_WORLD_MIN_SPEEDUP" 'BEGIN { exit !(s < m) }'; then
    echo "FAIL bc2cpp cpp-feature-checklist: speedup ${speedup}x is under SCRIPT_WORLD_MIN_SPEEDUP=${SCRIPT_WORLD_MIN_SPEEDUP}"; exit 1
  fi
fi
echo "PASS bc2cpp cpp-feature-checklist"
