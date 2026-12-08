#!/usr/bin/env bash
# A Laravel application built with scripts/php-build.sh --composer (docs/notes/php-pathb.md, "Composer projects"):
#   tests/phpfe/laravel.sh DIR
# DIR is an installed application (composer create-project laravel/laravel DIR: .env with an APP_KEY, SQLite migrated).
# The script compiles its Blade views (php artisan view:cache), builds its artisan, and runs artisan commands with both
# the program and php: the stdout and the exit status of each must be php's. The build cache (build/phpfe/cache, or
# PHPFE_CACHE) makes a second run take seconds.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
app=${1:?usage: tests/phpfe/laravel.sh DIR}
app=$(cd "$app" && pwd) || exit 2
php=${PHP:-php}
[ -f "$app/artisan" ] && [ -f "$app/vendor/autoload.php" ] || { echo "laravel: $app is not an installed Laravel application"; exit 2; }
work=${TMPDIR:-/tmp}/phpfe-laravel.$$
mkdir -p "$work"
trap 'rm -rf "$work"' EXIT

# The console's width is the terminal's: the same for both, whatever runs the script.
export COLUMNS=120 LINES=50

(cd "$app" && "$php" artisan view:cache > "$work/view-cache.log" 2>&1) ||
  { echo "FAIL laravel: php artisan view:cache: $(tail -3 "$work/view-cache.log")"; exit 1; }
start=$(date +%s)
if ! "$root/scripts/php-build.sh" "$app/artisan" --composer "$app" -o "$work/artisan" 2> "$work/build.err"; then
  echo "FAIL laravel: build: $(grep -v '^php-build: skipped' "$work/build.err" | head -5)"
  exit 1
fi
echo "laravel: built artisan in $(($(date +%s) - start)) s, $(grep -c '^php-build: skipped' "$work/build.err") files skipped"
grep '^php-build: skipped' "$work/build.err" | grep -v 'symfony/polyfill-uuid/bootstrap85.php: syntax error' | head -5 |
  sed 's/^/laravel: /'

fail=0
n=0
# One command a line (split on spaces). `inspire` prints a random quote, so it is not here.
while read -r -a argv; do
  [ "${#argv[@]}" -eq 0 ] && continue
  n=$((n + 1))
  (cd "$app" && "$work/artisan" "${argv[@]}" > "$work/got" 2> /dev/null < /dev/null); gs=$?
  (cd "$app" && "$php" artisan "${argv[@]}" > "$work/want" 2> /dev/null < /dev/null); ws=$?
  if [ "$gs" -ne "$ws" ] || ! cmp -s "$work/want" "$work/got"; then
    echo "FAIL laravel: artisan ${argv[*]}: status $gs (php $ws)"
    diff -a "$work/want" "$work/got" | head -10
    fail=1
  fi
done <<'EOF'
--version
list
about
env
route:list
route:list --json
config:show app
migrate:status
event:list
schedule:list
help migrate
db:show
model:show User
no-such-command
EOF
[ "$fail" -eq 0 ] && echo "laravel: $n artisan commands print what php prints"
exit "$fail"
