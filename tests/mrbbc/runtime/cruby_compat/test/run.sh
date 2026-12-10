#!/usr/bin/env bash
# The CRuby layer's test: each extension under this directory (cxtest, and erb's escape: a snapshot in erb_escape/ext, or the
# directory ERB_ESCAPE_DIR names)
# is built twice from the same C source, with CRuby's mkmf and against tests/mrbbc/runtime/cruby_compat, and its program
# (app.rb) runs under CRuby and lowered by mrbbc. The two outputs must be the same.
# Needs what the mrbbc backend needs (the pinned prism gem, a C compiler, the Onigmo library) and a CRuby with its headers.
# RUBY_CMD overrides the command that runs bc2cpp (default `bundle exec ruby`); CRUBY is the CRuby that runs the expected
# side (default `ruby`). MRBBC_GC_THRESHOLD=1 collects at every allocation in the lowered run.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
cx=$(cd "$here/.." && pwd)
root=$(cd "$here/../../../../.." && pwd)
rt=$root/tests/mrbbc/runtime
ruby_cmd=${RUBY_CMD:-bundle exec ruby}
cruby=${CRUBY:-ruby}
cd "$root"
scripts/setup-mrbbc.sh >/dev/null
scripts/setup-qbe.sh >/dev/null
onig_out=$("$rt/onigmo.sh") || exit 1
onig_inc=$(printf '%s\n' "$onig_out" | sed -n 1p)
onig_lib=$(printf '%s\n' "$onig_out" | sed -n 2p)
work=${TMPDIR:-/tmp}/cruby-compat.$$
mkdir -p "$work"
[ -n "${KEEP:-}" ] && echo "work: $work" >&2 || trap 'rm -rf "$work"' EXIT
cflags=(-DMRBBC_VALUE=8 -DMRBBC_GC_CONSERVATIVE=1)
cc -std=gnu11 -O1 -w "${cflags[@]}" -I"$onig_inc" -c "$rt/mrbrt.c" -o "$work/mrbrt.o"
cc -std=gnu11 -O1 -Wall -Wextra -Wno-unused-parameter -Werror "${cflags[@]}" -I"$cx" -c "$cx/cruby_rt.c" -o "$work/cruby_rt.o"

failed=0
# run_one NAME EXT_DIR APP INIT: the extension's sources are EXT_DIR/*.c, its Init function Init_INIT
run_one() {
  local name=$1 ext=$2 app=$3 init=$4 w=$work/$1
  mkdir -p "$w/cruby" "$w/mrbbc"
  # CRuby: mkmf builds the extension; the program runs with it required
  cp "$ext"/*.c "$w/cruby/"
  cp "$ext"/*.h "$w/cruby/" 2>/dev/null || true
  printf "require 'mkmf'\ncreate_makefile('%s')\n" "$init" > "$w/cruby/extconf.rb"
  (cd "$w/cruby" && "$cruby" extconf.rb >/dev/null && make >/dev/null 2>"$w/cruby/make.log") || { cat "$w/cruby/make.log" >&2; return 1; }
  "$cruby" -I"$w/cruby" -r"$init" "$app" > "$w/expected.txt" 2>&1 || true
  # mrbbc: the program lowered with the extension's method names as native ones, the extension built against the layer
  natives=$(ruby "$cx/gen_names.rb" "$ext"/*.c | paste -sd, -)
  # the dispatcher of the extension's calls by name (gen_send.rb) goes before the program
  $ruby_cmd "$cx/gen_send.rb" bc2cpp/tools/mrbc_rb/bin/mrbc_rb build/mrbbc/mrbbc_lower "$w/mrbbc" "$ext"/*.c > "$w/mrbbc/program.rb"
  cat "$app" >> "$w/mrbbc/program.rb"
  BC2CPP_MRBBC_NATIVE=$natives OUT_DIR=$w/mrbbc OUT_SYMBOL=app $ruby_cmd bc2cpp/tools/bc2cpp/bc2cpp.rb --mrbbc-value=8 "$w/mrbbc/program.rb" > "$w/mrbbc/app.ir"
  $ruby_cmd scripts/pathb-qbe-emit.rb "$w/mrbbc/app.ir" > "$w/mrbbc/app.ssa"
  build/qbe/qbe "$w/mrbbc/app.ssa" > "$w/mrbbc/app.s"
  cc -c -x assembler "$w/mrbbc/app.s" -o "$w/mrbbc/app.o"
  local objs=()
  for c in "$ext"/*.c; do
    cc -std=gnu11 -O1 -w "${cflags[@]}" -I"$cx" -I"$ext" -c "$c" -o "$w/mrbbc/$(basename "$c" .c).o"
    objs+=("$w/mrbbc/$(basename "$c" .c).o")
  done
  cc -std=gnu11 -O1 -Wall -Werror "${cflags[@]}" "-DCX_INITS=X($init)" -I"$cx" -c "$cx/driver.c" -o "$w/mrbbc/driver.o"
  cc "$w/mrbbc/driver.o" "$w/mrbbc/app.o" "${objs[@]}" "$work/cruby_rt.o" "$work/mrbrt.o" "$onig_lib" -lm -o "$w/mrbbc/app"
  "$w/mrbbc/app" > "$w/out.txt" 2>&1 || true
  if diff -u "$w/expected.txt" "$w/out.txt"; then
    echo "cruby-compat $name: the lowered program with the extension matches CRuby ($(wc -l < "$w/out.txt") lines)"
  else
    echo "FAIL cruby-compat $name" >&2
    failed=1
  fi
}

run_one cxtest "$here/cxtest" "$here/cxtest/app.rb" cxtest
run_one erb-escape "${ERB_ESCAPE_DIR:-$here/erb_escape/ext}" "$here/erb_escape/app.rb" escape
exit $failed
