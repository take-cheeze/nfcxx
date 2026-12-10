#!/usr/bin/env bash
# Native world of scripts/pathb-c-emit.rb, the C backend of the mrbbc lowering (Path B IR to C99; tests/mrbbc/lower/run.sh
# runs it for MRBBC_BACKEND=c): the script compiled by mrbbc (tests/bc2cpp/run_worlds.rb --backend mrbbc) against CRuby on
# it, stdout, stderr and exit status byte for byte (an uncaught exception compares its report without the backtrace). The
# cases: the IR the emitter is for, lowered by tests/bc2cpp/pathb_c_emit_irs.rb (every 8th program of tests/mrbbc/lower, LP64,
# and every 24th also ILP32 with --no-ic --sym-ids; the emitter's own IR and pathb-qbe-emit.rb's), each from a file and one
# on stdin; two malformed IRs (exit 1); every IR of tests/pathb-ir and tests/mruby/pathb-edge, which are not the lowering's
# and are refused (exit 3); the usage error and a missing file. Prints the best wall time of CRuby and the native build on
# the emitter's own IR. Native only: the bc2cpp C++ route (worlds.list) does not build it.
#   SCRIPT_WORLD_BACKEND=mrbbc bundle exec bash tests/bc2cpp/run_pathb_c_emit.sh
cd "$(dirname "$0")/../.."
root=$PWD
if [ "${SCRIPT_WORLD_BACKEND:-cpp}" != mrbbc ]; then
  echo "SKIP bc2cpp pathb-c-emit: a native world only (SCRIPT_WORLD_BACKEND=mrbbc)"
  exit 0
fi
ruby_bin=${BC2CPP_RUBY:-ruby}
"$ruby_bin" -e 'exit Gem::Version.new(RUBY_VERSION) >= Gem::Version.new("4.0")' ||
  { echo "FAIL mrbbc pathb_c_emit: needs Ruby 4.0, have $("$ruby_bin" -e 'print RUBY_VERSION')"; exit 1; }
mkdir -p build/bc2cpp
irs=build/bc2cpp/pathb_c_emit_ir
rm -rf "$irs"
list=$("$ruby_bin" tests/bc2cpp/pathb_c_emit_irs.rb "$irs") || { echo "FAIL mrbbc pathb_c_emit: lowering the IR inputs failed"; exit 1; }
cases=build/bc2cpp/pathb_c_emit.mrbbc.cases
{
  printf '%s\n' "$list"
  echo "<$irs/pathb-c-emit.ir -"        # stdin, explicitly
  echo "<$(printf '%s\n' "$list" | head -n 1)"  # stdin, no argument
  for ir in tests/pathb-ir/*.ir tests/mruby/pathb-edge/*.ir; do echo "$ir"; done
  echo "$irs/bad_close.ir $irs/bad_close.ir"  # the usage line, status 1
  echo "!tests/pathb-ir/no_such_file.ir"      # an uncaught exception: the report without its backtrace
} > "$cases"
"$ruby_bin" "$root/bc2cpp/tools/script_world/compiled_run.rb" --backend mrbbc --script scripts/pathb-c-emit.rb \
  --tail 'rc = main(ARGV)\nexit(rc) if rc != 0\n' --entry 'main(ARGV)' --cases "$cases" \
  --bench "$irs/pathb-c-emit.ir" --bench-status 0 --repeat 1 --chdir "$root" || { echo "FAIL mrbbc pathb_c_emit: the cases differ"; exit 1; }
echo "PASS mrbbc pathb_c_emit"
