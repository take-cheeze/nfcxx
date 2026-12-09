#!/usr/bin/env bash
# A Laravel application built with scripts/php-build.sh --composer (docs/notes/php-pathb.md, "Composer projects"):
#   tests/phpfe/laravel.sh DIR
# DIR is an installed application (composer create-project laravel/laravel DIR: .env with an APP_KEY, SQLite migrated).
# The script compiles its Blade views (tools/phpfe/laravel_views.php: view:cache and the views code names by a path),
# builds its artisan, and runs artisan commands with both the program and php: the stdout and the exit status of each
# must be php's. Then it builds public/index.php and requests pages from the program under --serve and from php -S:
# the status and the body of each must be php's (the /up page's "rendered in" time aside). The build cache
# (build/phpfe/cache, or PHPFE_CACHE) makes a second run take seconds.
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

"$php" "$root/tools/phpfe/laravel_views.php" "$app" > "$work/views.log" 2>&1 ||
  { echo "FAIL laravel: compiling the views: $(tail -3 "$work/views.log")"; exit 1; }
sed 's/^laravel_views/laravel/' "$work/views.log"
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

# public/index.php under --serve against php -S (with Laravel's router script, as `artisan serve` runs it).
if ! "$root/scripts/php-build.sh" "$app/public/index.php" --composer "$app" -o "$work/web" 2> "$work/web.err"; then
  echo "FAIL laravel: build public/index.php: $(grep -v '^php-build: skipped' "$work/web.err" | head -5)"
  exit 1
fi
port=$((20000 + $$ % 20000))
(cd "$app/public" && exec "$php" -S "127.0.0.1:$port" "$app/vendor/laravel/framework/src/Illuminate/Foundation/resources/server.php") \
  > "$work/ref.log" 2>&1 &
ref_pid=$!
(cd "$app" && exec "$work/web" --serve "127.0.0.1:$((port + 1))" -t public) > "$work/got.log" 2>&1 &
got_pid=$!
trap 'kill $ref_pid $got_pid 2> /dev/null; rm -rf "$work"' EXIT
for p in $port $((port + 1)); do
  for _ in $(seq 50); do curl -s -o /dev/null "http://127.0.0.1:$p/up" && break; sleep 0.1; done
done
nw=0
for path in / /up /no-such-page; do
  nw=$((nw + 1))
  for p in $port $((port + 1)); do
    code=$(curl -s -o "$work/page.$p" -w '%{http_code}' "http://127.0.0.1:$p$path")
    { echo "$code"; sed 's/[0-9.]*ms/Nms/g' "$work/page.$p"; } > "$work/resp.$p"
  done
  if ! cmp -s "$work/resp.$port" "$work/resp.$((port + 1))"; then
    echo "FAIL laravel: GET $path: $(head -1 "$work/resp.$((port + 1))") (php -S $(head -1 "$work/resp.$port"))"
    diff -a "$work/resp.$port" "$work/resp.$((port + 1))" | head -10
    fail=1
  fi
done
[ "$fail" -eq 0 ] && echo "laravel: $nw pages answer as php -S does"
exit "$fail"
