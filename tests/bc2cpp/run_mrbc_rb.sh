#!/usr/bin/env bash
# The mrbc_rb golden comparison (bc2cpp/tools/mrbc_rb/golden_test.rb): the Ruby RITE emitter's bytes against the fork's
# `mrbc -g`, built here from the pinned world's 3rd/mruby with its own build config (the default one, as the emitter was
# checked). Then the other two checks that need that oracle: cli_test.rb (bin/mrbc_rb, every output format of mrbc, also on
# the several-file gem sets with -g -S), codedump_test.rb (the instruction listing of mrbc -v) integration_test.rb (bc2cpp's own loader through the emitter), lib_test.rb (MrbcRb::Cli and the tree-based CDump), structured_test.rb (the emitter's irep tree equals the parsed image), it_param_test.rb (the opt-in `it` block parameter; no oracle needed) embedded_vars_test.rb (mruby 4.1's opt-in `"#@ivar"` interpolation; no oracle needed) and mruby41_test.rb (4.1's opt-in codegen fixes; no oracle needed). Fails if the
# oracle does not build or any comparison differs. Runs with the root Gemfile (Prism 1.9.0).
#   BC2CPP_RPG_DIR=dir        use an existing rpg-maker-clone checkout (tests/bc2cpp/fetch.sh)
#   MRBC_RB_CLI_SAMPLE=n      cli_test.rb, codedump_test.rb: check only every n-th single file of bc2cpp/ (default: all; ~2 min)
set -eu
cd "$(dirname "$0")/../.."
root=$PWD
. tests/bc2cpp/fetch.sh
bc2cpp_fetch || exit 1

mkdir -p build/bc2cpp
jobs=$(nproc 2>/dev/null || echo 4)
mruby=$bc2cpp_root/3rd/mruby
# BUNDLE_GEMFILE: the fork has a Gemfile of its own, which must not be the one bundler picks up here.
(cd "$mruby" && env -u LD BUNDLE_GEMFILE="$root/Gemfile" bundle exec rake -j"$jobs") > build/bc2cpp/mrbc_rb-oracle.log 2>&1 ||
  { tail -20 build/bc2cpp/mrbc_rb-oracle.log; echo "FAIL mrbc_rb: building the fork's mrbc failed"; exit 1; }

echo "mrbc_rb: oracle $mruby/bin/mrbc (world rpg-maker-clone $(git -C "$bc2cpp_root" rev-parse --short HEAD), fork $(git -C "$mruby" rev-parse --short HEAD))"
export MRBC="$mruby/bin/mrbc"
# The self build bakes every bc2cpp tool source through mrbc (host-libs/mruby-bc2cpp-sources), which refuses a source
# mruby cannot compile, such as a scope over its local-variable limit ("too many local variables" in bc2cpp.rb's
# BC2CPP_MAIN). cli_test.rb skips a source the emitter refuses, so this compiles each one with the fork's mrbc.
mrbc_failed=0
while IFS= read -r src; do
  if ! err=$("$MRBC" -o /dev/null "$src" 2>&1); then
    echo "FAIL mrbc_rb: the fork's mrbc refuses $src: ${err%%$'\n'*}"
    mrbc_failed=1
  fi
done < <(find bc2cpp/tools -name '*.rb' | sort)
[ "$mrbc_failed" = 0 ] || exit 1
echo "mrbc_rb: the fork's mrbc compiles every bc2cpp tool source"
bash tests/bc2cpp/run_parallel.sh <<'CMDS'
bundle exec ruby bc2cpp/tools/mrbc_rb/golden_test.rb
bundle exec ruby bc2cpp/tools/mrbc_rb/cli_test.rb
bundle exec ruby bc2cpp/tools/mrbc_rb/codedump_test.rb
bundle exec ruby bc2cpp/tools/mrbc_rb/integration_test.rb
bundle exec ruby bc2cpp/tools/mrbc_rb/lib_test.rb
bundle exec ruby bc2cpp/tools/mrbc_rb/structured_test.rb
bundle exec ruby bc2cpp/tools/mrbc_rb/mruby_build_test.rb
bundle exec ruby bc2cpp/tools/mrbc_rb/it_param_test.rb
bundle exec ruby bc2cpp/tools/mrbc_rb/eval_locals_test.rb
bundle exec ruby bc2cpp/tools/mrbc_rb/embedded_vars_test.rb
bundle exec ruby bc2cpp/tools/mrbc_rb/mruby41_test.rb
CMDS
