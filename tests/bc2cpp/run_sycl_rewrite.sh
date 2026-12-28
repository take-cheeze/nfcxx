#!/usr/bin/env bash
# bc2cpp world: scripts/sycl-rewrite.rb, nfcxx's SYCL device-side rewrite (the first slice of the SYCL front end), compiled
# by bc2cpp as a closed world (the script-world build kind, bc2cpp/tools/script_world/) on the mruby fork of the pinned
# rpg-maker-clone (tests/bc2cpp/fetch.sh). The check: the accepted and refused SYCL sources of tests/gpu/sycl, the usage
# and missing-file paths, the sealed executable's stdout, stderr and exit status are byte-identical to the mruby
# interpreter's on the same script. Prints the best-of-N wall time of the interpreter, the compiled build and
# CRuby on the benchmark source, and the speedup of the compiled build.
#   SYCL_REWRITE_BENCH_SRC=file  the source to time (default tests/gpu/sycl/vecadd.cpp, 1 KB: the timing is dominated by
#                                process startup, so this checks the sealed build runs, not how fast it is)
#   PATHB_BENCH_REPEAT=N         runs per runtime, best kept (default 3)
#   SCRIPT_WORLD_MIN_SPEEDUP=X   also fail when the compiled build is under X times the interpreter
#   BC2CPP_RPG_DIR=dir           an existing rpg-maker-clone checkout instead of the pinned one
# Needs Ruby 4.0 with the prism and rbs gems, rake, a C/C++ compiler, bison and make. Without them it prints a skip.
cd "$(dirname "$0")/../.."
root=$PWD
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "FAIL mrbbc sycl_rewrite: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 1; }
mkdir -p build/bc2cpp
cases=build/bc2cpp/sycl_rewrite.mrbbc.cases
{
  for src in $(find tests/gpu/sycl -maxdepth 1 -name '*.cpp' | LC_ALL=C sort); do
    echo "$src"                                        # accepted (vecadd, vecadd_device) or refused (refuse_2d, refuse_none, status 3)
  done
  echo "--bogus tests/gpu/sycl/vecadd.cpp"              # the usage line, status 1
  echo "-"                                               # stdin as the source: a usage error (no file), status 1
  echo "tests/gpu/sycl/no_such_file.cpp"                # a missing file: main reports it and returns status 1
} > "$cases"
"$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --script scripts/sycl-rewrite.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
  --bench tests/gpu/sycl/vecadd.cpp --repeat 1 --chdir "$root" || { echo "FAIL mrbbc sycl_rewrite: the cases differ"; exit 1; }
echo "PASS mrbbc sycl_rewrite"
