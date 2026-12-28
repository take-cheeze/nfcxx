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
"$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --script scripts/cpp-feature-checklist.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
  --bench "$c/checklist.md" --repeat 1 --chdir "$root" || { echo "FAIL mrbbc cpp_feature_checklist: the cases differ"; exit 1; }
echo "PASS mrbbc cpp_feature_checklist"
