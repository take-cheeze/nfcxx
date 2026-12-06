#!/usr/bin/env bash
# Compile a PHP program to a native executable through the PHP front end and Path B (docs/notes/php-pathb.md):
#
#   scripts/php-build.sh prog.php -o prog [--emit-ir] [--keep DIR]
#
# prog.php --php with php-ast (tools/phpfe/php_ast_dump.php)--> PHP's syntax tree --tools/phpfe (php_lower)--> Path B IR --scripts/pathb-qbe-emit.rb--> QBE IL --build/qbe/qbe--> assembly
#   --cc (with tools/phpfe/runtime)--> prog
#
# --emit-ir prints the IR and stops. --keep DIR keeps the intermediate files (prog.ir, prog.ssa, prog.s) in DIR. The front
# end and the runtime are built into build/phpfe when their sources are newer; QBE is built by scripts/setup-qbe.sh when
# build/qbe/qbe is missing. Exit status 3: the program uses a construct outside the subset (the message names it).
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
src=$root/tools/phpfe
build=$root/build/phpfe

in= out= emit_ir=0 keep=
while [ $# -gt 0 ]; do
  case "$1" in
    -o) out=$2; shift 2 ;;
    --emit-ir) emit_ir=1; shift ;;
    --keep) keep=$2; shift 2 ;;
    -*) echo "php-build: unknown option $1" >&2; exit 2 ;;
    *) in=$1; shift ;;
  esac
done
if [ -z "$in" ] || { [ "$emit_ir" -eq 0 ] && [ -z "$out" ]; }; then
  echo "usage: scripts/php-build.sh prog.php -o prog [--emit-ir] [--keep DIR]" >&2
  exit 2
fi

mkdir -p "$build"
# Rebuild the front end and the runtime when a source is newer than the product.
stale() {
  local product=$1; shift
  [ -e "$product" ] || return 0
  local f
  for f in "$@"; do [ "$f" -nt "$product" ] && return 0; done
  return 1
}
fe_srcs=("$src"/php_tree.cpp "$src"/php_lower.cpp "$src"/php_lower_main.cpp "$src"/php_tree.hpp "$src"/php_lower.hpp \
  "$src"/php_builtins.inc "$src"/runtime/phprt.h)
if stale "$build/php_lower" "${fe_srcs[@]}"; then
  c++ -std=c++17 -O2 -DPHPFE_AST_DUMP="\"$src/php_ast_dump.php\"" -o "$build/php_lower.tmp.$$" "$src"/php_tree.cpp \
    "$src"/php_lower.cpp "$src"/php_lower_main.cpp
  mv "$build/php_lower.tmp.$$" "$build/php_lower"
fi
rt_srcs=("$src"/runtime/phprt.c "$src"/runtime/phprt_obj.c "$src"/runtime/phprt.h "$src"/runtime/phprt_int.h \
  "$src"/runtime/phprt_builtins_more.inc "$src"/php_builtins.inc)
if stale "$build/phprt.o" "${rt_srcs[@]}"; then
  cc -std=c11 -O2 -c -o "$build/phprt_core.o.tmp.$$" "$src"/runtime/phprt.c
  cc -std=c11 -O2 -c -o "$build/phprt_obj.o.tmp.$$" "$src"/runtime/phprt_obj.c
  ld -r -o "$build/phprt.o.tmp.$$" "$build/phprt_core.o.tmp.$$" "$build/phprt_obj.o.tmp.$$"
  rm -f "$build/phprt_core.o.tmp.$$" "$build/phprt_obj.o.tmp.$$"
  mv "$build/phprt.o.tmp.$$" "$build/phprt.o"
fi
if stale "$build/driver.o" "$src"/runtime/driver.c "$src"/runtime/phprt.h; then
  cc -std=c11 -O2 -c -o "$build/driver.o.tmp.$$" "$src"/runtime/driver.c
  mv "$build/driver.o.tmp.$$" "$build/driver.o"
fi

if [ "$emit_ir" -eq 1 ]; then
  exec "$build/php_lower" "$in"
fi

[ -x "$root/build/qbe/qbe" ] || "$root/scripts/setup-qbe.sh" >&2

if [ -n "$keep" ]; then
  work=$keep
  mkdir -p "$work"
else
  work=$(mktemp -d "${TMPDIR:-/tmp}/php-build.XXXXXX")
  trap 'rm -rf "$work"' EXIT
fi
base=$(basename "$in" .php)
status=0
"$build/php_lower" "$in" > "$work/$base.ir" || status=$?
[ "$status" -eq 0 ] || exit "$status"
"$root/scripts/mrb.rb" "$root/scripts/pathb-qbe-emit.rb" "$work/$base.ir" > "$work/$base.ssa"
"$root/build/qbe/qbe" -o "$work/$base.s" "$work/$base.ssa"
cc -o "$out" "$work/$base.s" "$build/phprt.o" "$build/driver.o" -lm
