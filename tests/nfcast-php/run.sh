#!/usr/bin/env bash
# PHP on nfcast: the programs of tests/phpfe/run lowered by tools/phpfe (php_lower) and run by nfcast's IR interpreter
# (lib/ast/rb/nfcast_rb.cpp) with tools/phpfe/nfcast/nfcast_php_main.cpp, against the same runtime as the compiled
# programs: stdout and the exit status must equal php's. The runtime's PHP files (spl, reflection, date, ...) run as
# preludes, lowered the same way. docs/notes/poly.md, "PHP on nfcast". Exit 77 without php or its php-ast extension.
#   NFCAST_PHP_ONLY=PATTERN   only the programs whose name matches the shell pattern
#   NFCAST_PHP_CXX=COMPILER   what builds the runner (default c++; "$root/nfcxx" with NFCXX_BACKEND=pathb or gcc)
set -u
shopt -s nullglob
root=$(cd "$(dirname "$0")/../.." && pwd)
php=${PHP:-php}
if ! command -v "$php" > /dev/null 2>&1 || ! "$php" -r 'exit(extension_loaded("ast") ? 0 : 1);' 2> /dev/null; then
  echo "nfcast-php: skipped (needs php with the php-ast extension)"
  exit 77
fi
"$root/scripts/php-build.sh" --emit-ir "$root/tests/phpfe/run/arith.php" > /dev/null || { echo "nfcast-php: the front end does not build"; exit 1; }
work=$(mktemp -d "${TMPDIR:-/tmp}/nfcast-php.XXXXXX")
trap 'rm -rf "$work"' EXIT
lower=$root/build/phpfe/php_lower
export PHPFE_AST_DUMP=$root/tools/phpfe/php_ast_dump.php
libs=(-lpcre2-8 -lsqlite3 -lmariadb -lmagic -lgd -lwebp -lcurl -lcrypto -lcrypt -largon2 -lm -ldl)
# NFCAST_PHP_CXX: the compiler of the runner and the interpreter (default c++; ./nfcxx builds them as lib/poly's PHP backend is built)
cxx=${NFCAST_PHP_CXX:-c++} sib=-foptimize-sibling-calls
case $cxx in *nfcxx) sib= ;; esac
$cxx -std=c++17 -O2 $sib -I "$root/lib/ast/rb" "$root/tools/phpfe/nfcast/nfcast_php_main.cpp" \
  "$root/lib/ast/rb/nfcast_rb.cpp" "$root/build/phpfe/phprt.o" -rdynamic "${libs[@]}" -o "$work/nfcast-php" ||
  { echo "FAIL nfcast-php (build)"; exit 1; }
preludes=() && mkdir -p "$work/pre"
for p in spl reflection date dom random mysqli fileinfo gd curl; do
  "$lower" --defer-missing --id "$p" "$root/tools/phpfe/runtime/$p.php" > "$work/pre/$p.ir" || { echo "FAIL nfcast-php (prelude $p)"; exit 1; }
  preludes+=(-p "$p=$work/pre/$p.ir")
done
exts=
for e in mbstring ctype iconv dom pdo pdo_sqlite fileinfo gd; do
  if ! "$php" -n $exts -r "exit(extension_loaded('$e') ? 0 : 1);" 2> /dev/null &&
    "$php" -n $exts -d extension=$e -r "exit(extension_loaded('$e') ? 0 : 1);" 2> /dev/null; then
    exts="$exts -d extension=$e"
  fi
done
fail=0 n=0 refused=0
for f in "$root"/tests/phpfe/run/*.php; do
  base=$(basename "$f" .php)
  case $base in ${NFCAST_PHP_ONLY:-*}) ;; *) continue ;; esac
  n=$((n + 1))
  if ! "$lower" --id 0 "$f" > "$work/$base.ir" 2> "$work/$base.lerr"; then
    echo "FAIL nfcast-php $base (php_lower)"; head -3 "$work/$base.lerr"; fail=1; continue
  fi
  (cd "$(dirname "$f")" && "$php" -n $exts -d error_reporting=22527 -d display_errors=0 -d log_errors=0 "$f" > "$work/$base.want" 2> /dev/null); want=$?
  (cd "$(dirname "$f")" && "$work/nfcast-php" "${preludes[@]}" "$work/$base.ir" "$f" > "$work/$base.got" 2> "$work/$base.err"); got=$?
  if [ $got = 2 ] && grep -q '^nfcast-php: ' "$work/$base.err"; then
    echo "FAIL nfcast-php $base (refused by the interpreter)"; head -3 "$work/$base.err"; refused=$((refused + 1)); fail=1
  elif [ $got != $want ] || ! cmp -s "$work/$base.want" "$work/$base.got"; then
    echo "FAIL nfcast-php $base (status $got, php $want)"; diff "$work/$base.want" "$work/$base.got" | head -8; head -3 "$work/$base.err"; fail=1
  fi
done
[ $fail = 0 ] && echo "ok   nfcast-php: $n programs, output and status as php's"
exit $fail
