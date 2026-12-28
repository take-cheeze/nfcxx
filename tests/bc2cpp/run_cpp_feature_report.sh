#!/usr/bin/env bash
# bc2cpp world: scripts/cpp-feature-report.rb, nfcxx's cpp-features report generator (checklist and probe results to the Markdown matrix), compiled by bc2cpp as a closed world (the script-world build kind,
# bc2cpp/tools/script_world/) on the mruby fork of the pinned rpg-maker-clone (tests/bc2cpp/fetch.sh). The check: the matrix for valid inputs (including a `|` in a version cell), each invalid-result error path, the usage and missing-file paths;
# The sealed executable's stdout, stderr and exit status are byte-identical to the mruby interpreter's on every case.
# Prints the best-of-N wall time of the interpreter, the compiled build and CRuby on the benchmark input, and the speedup
# of the compiled build.
#   CPP_FEATURE_REPORT_BENCH=file   the benchmark input (default tests/bc2cpp/cpp_feature/checklist.tsv tests/bc2cpp/cpp_feature/results.tsv)
#   PATHB_BENCH_REPEAT=N         runs per runtime, best kept (default 3)
#   SCRIPT_WORLD_MIN_SPEEDUP=X   also fail when the compiled build is under X times the interpreter
#   BC2CPP_RPG_DIR=dir           an existing rpg-maker-clone checkout instead of the pinned one
# Needs Ruby 4.0 with the prism and rbs gems, rake, a C/C++ compiler, bison and make. Without them it prints a skip.
cd "$(dirname "$0")/../.."
root=$PWD
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "FAIL mrbbc cpp_feature_report: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 1; }
mkdir -p build/bc2cpp
cases=build/bc2cpp/cpp_feature_report.mrbbc.cases
c=tests/bc2cpp/cpp_feature
{
  echo "$c/checklist.tsv $c/results.tsv"
  echo "$c/checklist_pipe.tsv $c/results_pipe.tsv"   # a `|` in a version cell becomes &#124;
  echo "$c/checklist.tsv $c/results_pipe.tsv"
  for f in short unknown_key unknown_route duplicate; do
    echo "$c/checklist.tsv $c/results_$f.tsv"        # each one an error: a message on stderr, status 1
  done
  echo "$c/checklist.tsv"                              # the usage line, status 1
  echo "$c/checklist.tsv $c/results.tsv extra"         # the usage line
  echo "$c/no_such.tsv $c/results.tsv"                 # a missing file: main reports it, status 1
  echo "$c/checklist.tsv $c/no_such.tsv"
} > "$cases"
"$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --script scripts/cpp-feature-report.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
  --bench "$c/checklist.tsv $c/results.tsv" --repeat 1 --chdir "$root" || { echo "FAIL mrbbc cpp_feature_report: the cases differ"; exit 1; }
echo "PASS mrbbc cpp_feature_report"
