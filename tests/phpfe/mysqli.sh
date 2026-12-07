#!/usr/bin/env bash
# Compare phpfe and PHP against the same test database using temporary tables.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
php=${PHP:-php}
: "${PHPFE_MYSQL_DATABASE:?Set PHPFE_MYSQL_DATABASE to the name of the test database}"
: "${PHPFE_MYSQL_USER:?Set PHPFE_MYSQL_USER to the test database user}"
export PHPFE_MYSQL_PASSWORD=${PHPFE_MYSQL_PASSWORD:-}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
fixture=$root/tests/phpfe/mysqli/query.php
for mode in plain --unbox; do
  flags=()
  if [[ $mode != plain ]]; then flags+=("$mode"); fi
  "$root/scripts/php-build.sh" "$fixture" "${flags[@]}" -o "$work/query"
  "$work/query" > "$work/got"
  # Connect with phpfe first so a fresh MySQL server exercises full authentication.
  if [[ $mode == plain ]]; then
    XDEBUG_MODE=off "$php" -d display_errors=stderr "$fixture" > "$work/want"
  fi
  diff -au "$work/want" "$work/got"
done
echo "phpfe: mysqli matches PHP in normal and unboxed builds"
