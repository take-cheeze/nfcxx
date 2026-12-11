#!/usr/bin/env bash
# bc2cpp world: scripts/pathb-wasm-emit.rb, nfcxx's Path B IR to WebAssembly emitter (3.2K lines of mruby), compiled by
# bc2cpp as a closed world (the script-world build kind, bc2cpp/tools/script_world/) on the mruby fork of the pinned
# rpg-maker-clone (tests/bc2cpp/fetch.sh). The check: every IR of tests/pathb-ir with the default options and with
# --names, the --asan, --memory64 and --threads variants on a sample, the refused and malformed IR, the usage and error
# paths, and an uncaught exception. The sealed executable's stdout, stderr and exit status are byte-identical to the
# mruby interpreter's on the same script (an uncaught exception compares its report without the backtrace).
# Prints the best-of-N wall time of the interpreter, the compiled build and CRuby on the benchmark IR, and the speedup
# of the compiled build.
#   PATHB_WASM_BENCH_IR=file     the IR to time (default tests/pathb-ir/bool_load.ir: the emitter refuses the 3.4 MB eh_libstdcxx_throw.ir, a variadic call)
#   PATHB_BENCH_REPEAT=N         runs per runtime, best kept (default 3)
#   SCRIPT_WORLD_MIN_SPEEDUP=X   also fail when the compiled build is under X times the interpreter
#   BC2CPP_RPG_DIR=dir           an existing rpg-maker-clone checkout instead of the pinned one
# Needs Ruby 4.0 with the prism and rbs gems, rake, a C/C++ compiler, bison and make. Without them it prints a skip.
cd "$(dirname "$0")/../.."
root=$PWD
# The cases, one command line each (both backends: world_cases > FILE). A line starting with ! is an uncaught exception.
world_cases() {
  # The cases, one command line each. The runner gives every case an empty stdin.
    for ir in $(find tests/pathb-ir -maxdepth 1 -name '*.ir' | LC_ALL=C sort); do
      echo "$ir"
    done
    for ir in $(find tests/pathb-ir -maxdepth 1 -name '*.ir' | LC_ALL=C sort | head -12); do
      echo "--names $ir"
    done
    sample=tests/pathb-ir/asm_barrier.ir
    echo "--asan tests/pathb-ir/asm_barrier.ir"
    echo "--memory64 tests/pathb-ir/asm_barrier.ir"
    echo "--threads tests/pathb-ir/asm_barrier.ir"
    echo "--emscripten tests/pathb-ir/asm_barrier.ir"
    echo "tests/pathb-ir-opt/prune.ir"                    # refused: a node this emitter does not handle (status 3)
    for ir in $(find tests/mruby/pathb-edge tests/mruby/pathb-cil-edge -name '*.ir' 2>/dev/null | LC_ALL=C sort); do
      echo "$ir" # malformed IR: each one an error (status 1)
    done
    echo "--bogus tests/pathb-ir/asm_barrier.ir"          # the usage line, status 1
    echo "--asan --emscripten tests/pathb-ir/asm_barrier.ir" # combined flags refused, status 1
    echo "!tests/pathb-ir/no_such_file.ir"                # an uncaught exception: the report without its backtrace
}
# The native route (tests/bc2cpp/run_worlds.rb): the script is the program, compiled by mrbbc, and the same
# cases are compared with CRuby on it. It needs no world checkout or rake.
if [ "${SCRIPT_WORLD_BACKEND:-mrbbc}" = mrbbc ]; then
  ruby_bin=${BC2CPP_RUBY:-ruby}
  "$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
    { echo "FAIL mrbbc pathb_wasm_emit: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 1; }
  mkdir -p build/bc2cpp
  cases=build/bc2cpp/pathb_wasm_emit.mrbbc.cases
  RUBY=$ruby_bin world_cases > "$cases"
  "$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --jobs "${SCRIPT_WORLD_JOBS:-0}" --script scripts/pathb-wasm-emit.rb \
    --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
    --bench "tests/pathb-ir/bool_load.ir" --bench-status 0 --repeat 1 --chdir "$root" || { echo "FAIL mrbbc pathb_wasm_emit: the cases differ"; exit 1; }
  echo "PASS mrbbc pathb_wasm_emit"
  exit 0
fi
. tests/bc2cpp/fetch.sh
command -v ruby >/dev/null || { echo "SKIP bc2cpp pathb-wasm-emit: ruby not installed"; exit 0; }
ruby -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "SKIP bc2cpp pathb-wasm-emit: needs Ruby 4.0, have $(ruby -e 'print RUBY_VERSION')"; exit 0; }
ruby -e 'require "prism"; require "rbs"' 2>/dev/null || { echo "SKIP bc2cpp pathb-wasm-emit: the prism and rbs gems are missing"; exit 0; }
command -v rake >/dev/null || { echo "SKIP bc2cpp pathb-wasm-emit: rake not installed"; exit 0; }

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
  { tail -20 build/bc2cpp/mrbc.log; echo "FAIL bc2cpp pathb-wasm-emit: building the probe mrbc failed"; exit 1; }

cases=build/bc2cpp/pathb_wasm_emit.cases
world_cases > "$cases"

log=build/bc2cpp/pathb_wasm_emit.log
bench=${PATHB_WASM_BENCH_IR:-tests/pathb-ir/bool_load.ir}
(env -u LD ruby "$tree/tools/script_world/compiled_run.rb" --script scripts/pathb-wasm-emit.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" --bench "$bench" \
  --repeat "${PATHB_BENCH_REPEAT:-3}" --bench-status 0 --chdir "$root") 2>&1 | tee "$log"
[ "${PIPESTATUS[0]}" = 0 ] || { echo "FAIL bc2cpp pathb-wasm-emit: the runner failed"; exit 1; }
grep -q -E '^cases: ([0-9]+)/\1 ' "$log" || { echo "FAIL bc2cpp pathb-wasm-emit: the cases differ"; exit 1; }

speedup=$(sed -nE 's/^bc2cpp speedup over the mruby interpreter: ([0-9.]+)x.*/\1/p' "$log" | head -1)
if [ -n "$speedup" ]; then
  echo "bc2cpp pathb-wasm-emit: compiled over interpreted mruby: ${speedup}x"
  [ -n "${GITHUB_STEP_SUMMARY:-}" ] && {
    echo "pathb-wasm-emit.rb, $bench: compiled over interpreted mruby **${speedup}x**"
    sed -nE '/^(mruby|CRuby)/p' "$log" | sed 's/^/- /'
  } >> "$GITHUB_STEP_SUMMARY"
  if [ -n "${SCRIPT_WORLD_MIN_SPEEDUP:-}" ] &&
     awk -v s="$speedup" -v m="$SCRIPT_WORLD_MIN_SPEEDUP" 'BEGIN { exit !(s < m) }'; then
    echo "FAIL bc2cpp pathb-wasm-emit: speedup ${speedup}x is under SCRIPT_WORLD_MIN_SPEEDUP=${SCRIPT_WORLD_MIN_SPEEDUP}"; exit 1
  fi
fi
echo "PASS bc2cpp pathb-wasm-emit"
