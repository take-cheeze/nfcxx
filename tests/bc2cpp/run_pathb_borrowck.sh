#!/usr/bin/env bash
# bc2cpp world: scripts/pathb-borrowck.rb, nfcxx's local lifetime checker for Path B IR (docs/notes/pathb-borrowck.md),
# compiled by bc2cpp as a closed world (the script-world build kind, bc2cpp/tools/script_world/) on the mruby fork of the
# pinned rpg-maker-clone (tests/bc2cpp/fetch.sh). The check: for every IR of tests/pathb-borrow, in each mode the
# interpreted run uses (plain, --infer-loan-ends, --infer-summaries, --emitted-only, with the two effects files) and with the
# driver's options (--assume-calls, --lenient-init, --heap-use, --jobs, --cache and every effects file), plus
# the usage, error and refusal paths, the sealed executable's stdout, stderr and exit status are byte-identical to the
# mruby interpreter's on the same script (an uncaught exception, the one case with a backtrace, compares its report
# without it: compiled code has no line table). Prints the best-of-N wall time of the interpreter, the compiled build
# and CRuby on the benchmark IR, and the speedup of the compiled build.
#   PATHB_BORROW_BENCH_IR=file   the IR to time (default tests/pathb-ir/eh_libstdcxx_throw.ir, 3.4 MB: the checker
#                                refuses it with status 3 after parsing it, so the timing measures the parse)
#   PATHB_BENCH_REPEAT=N         runs per runtime, best kept (default 3)
#   SCRIPT_WORLD_MIN_SPEEDUP=X   also fail when the compiled build is under X times the interpreter
#   BC2CPP_RPG_DIR=dir           an existing rpg-maker-clone checkout instead of the pinned one
# Needs Ruby 4.0 with the prism and rbs gems, rake, a C/C++ compiler, bison and make. Without them it prints a skip.
# BC2CPP_STACK_BLOCKS=0: bc2cpp's frame-local blocks (Bc2cppBlock) miscompile in this script's Enumerable#all? with a
# block called from the summary inference (a yielded block fallback reads a dead upvar; the 11 cases that hit it pass
# with the knob off). Every block is then a heap proc. The root cause is open: docs/notes/bc2cpp-migration.md.
export BC2CPP_STACK_BLOCKS=0
cd "$(dirname "$0")/../.."
root=$PWD
# A program large enough for the processes of --jobs (PARALLEL_FROM in the checker): functions that return their argument, each
# through the one 20 before it, so that 20 can be done beside each other, and one that returns the address of its local that way.
many_functions() {
  "${RUBY:-ruby}" - <<'RUBY'
puts '(ir-module "many" (layout (pointer 8) (int 4)))'
steps = 12.times.map { |k|
  "(let %#{4 * k + 2} int (load int $\"a\")) (let %#{4 * k + 3} int (wadd int %#{4 * k + 2} (const int #{k}))) " \
  "(if %1 (then (store int $\"a\" %#{4 * k + 3}) (store int $\"b\" %#{4 * k + 2})) (else (store int $\"b\" %#{4 * k + 3})))" }.join("\n")
start = '(slot "a" int 4 4) (slot "b" int 4 4) (decl %0 param) (decl %1 param) (decl $"a" val) (store int $"a" (const int 0)) ' \
        '(decl $"b" val) (store int $"b" (const int 1))'
200.times { |i|
  before = i < 20 ? '%0' : "(call (ptr int) &\"step#{i - 20}\" %0 %1)"
  puts "(function \"step#{i}\" (ret (ptr int)) (params (param %0 \"p\" (ptr int)) (param %1 \"c\" bool)) #{start}\n#{steps}\n(return #{before}))"
}
puts '(function "last" (ret (ptr int)) (params (param %1 "c" bool)) (slot "x" int 4 4) (decl %1 param) (decl $"x" val) ' \
     '(store int $"x" (const int 1)) (return (call (ptr int) &"step199" $"x" %1)))'
RUBY
}
# The cases, one command line each (both backends: world_cases > FILE). A line starting with ! is an uncaught exception.
world_cases() {
  # The cases, one command line each. The effects files are the ones the test suite passes (tests/pathb-borrow/run.sh).
  effects="--effects scripts/pathb-libc.effects --effects scripts/pathb-runtime.effects"
    for ir in $(find tests/pathb-borrow -name '*.ir' | LC_ALL=C sort); do
      echo "$ir"
      echo "--infer-loan-ends $ir"
      echo "--infer-loan-ends --infer-summaries $ir"
      echo "$effects $ir"
      echo "--infer-loan-ends $effects $ir"
    done
    for ir in $(find tests/pathb-borrow/emitted -name '*.ir' | LC_ALL=C sort); do
      echo "--emitted-only $ir"
      echo "--emitted-only --infer-loan-ends $ir"
    done
    for eff in tests/pathb-borrow/contracts/*.effects tests/pathb-borrow/throws/*.effects; do
      for ir in $(find tests/pathb-borrow/cases -name '*.ir' | LC_ALL=C sort); do
        echo "--effects $eff $ir"
      done
    done
    # The options that the driver runs it with, with what became of each function; then with kept results, which each side
    # writes, reads again and must leave the same files of ({scratch}: compiled_run.rb); then with several processes. To read all
    # the effects files takes longer than most programs: the programs that use the library's have them all.
    flags="--infer-loan-ends --infer-summaries --assume-calls --lenient-init --heap-use --emitted-only --per-function"
    driver=$flags
    for eff in scripts/pathb-*.effects; do driver="$driver --effects $eff"; done
    for ir in $(find tests/pathb-borrow -name '*.ir' | LC_ALL=C sort); do
      echo "$flags $ir"
    done
    for ir in $(find tests/pathb-borrow/{elements,heap,iterators,library4,members,strings} -name '*.ir' | LC_ALL=C sort); do
      echo "$driver $ir"
    done
    for ir in $(find tests/pathb-borrow/{summaries,inferred,emitted} -name '*.ir' | LC_ALL=C sort); do
      echo "--cache {scratch} $flags $ir"
    done
    echo "--cache {scratch} $driver tests/pathb-ir/eh_libstdcxx_throw.ir"
    echo "$driver tests/pathb-ir/reflection_members.ir"
    many=build/bc2cpp/pathb_borrowck.many.ir
    many_functions > "$many"
    echo "$driver $many"
    echo "--jobs 2 $driver $many"
    echo "--jobs 2 --cache {scratch} $driver $many"
    echo "--jobs 0 $many"
    echo "--jobs"
    echo "--cache"
    echo "--emitted-only"                               # no file: the usage line (a blank line would be skipped)
    echo "--bogus tests/pathb-borrow/cases/$(ls tests/pathb-borrow/cases | head -1)"
    echo "--effects"                                    # --effects without its file
    echo "tests/pathb-borrow/cases/$(ls tests/pathb-borrow/cases | head -1) tests/pathb-borrow/cases/$(ls tests/pathb-borrow/cases | head -1)"
    echo "!tests/pathb-borrow/no_such_file.ir"          # an uncaught exception: the report without its backtrace
}
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "FAIL mrbbc pathb_borrowck: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 1; }
mkdir -p build/bc2cpp
cases=build/bc2cpp/pathb_borrowck.mrbbc.cases
RUBY=$ruby_bin world_cases > "$cases"
"$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --jobs "${SCRIPT_WORLD_JOBS:-0}" --script scripts/pathb-borrowck.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
  --bench "tests/pathb-ir/eh_libstdcxx_throw.ir" --bench-status 3 --repeat 1 --chdir "$root" || { echo "FAIL mrbbc pathb_borrowck: the cases differ"; exit 1; }
echo "PASS mrbbc pathb_borrowck"
