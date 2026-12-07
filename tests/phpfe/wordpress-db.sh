#!/usr/bin/env bash
# Exercise WordPress's wpdb with a pristine WordPress source tree and a test database.
set -euo pipefail
if [[ $# != 1 || ! -f $1/wp-settings.php ]]; then
  echo "usage: tests/phpfe/wordpress-db.sh WORDPRESS_DIR" >&2
  exit 2
fi
root=$(cd "$(dirname "$0")/../.." && pwd)
php=${PHP:-php}
: "${PHPFE_MYSQL_DATABASE:?Set PHPFE_MYSQL_DATABASE to the test database}"
: "${PHPFE_MYSQL_USER:?Set PHPFE_MYSQL_USER to the test database user}"
export PHPFE_MYSQL_PASSWORD=${PHPFE_MYSQL_PASSWORD:-}
export PHPFE_WORDPRESS_DIR
PHPFE_WORDPRESS_DIR=$(cd "$1" && pwd -P)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export PHPFE_WORDPRESS_CONTENT=$work/content
mkdir "$PHPFE_WORDPRESS_CONTENT"
fixture=$root/tests/phpfe/mysqli/wordpress.php
"$root/scripts/php-build.sh" "$fixture" "$PHPFE_WORDPRESS_DIR/wp-settings.php" \
  --root "$PHPFE_WORDPRESS_DIR/wp-includes" --defer-missing --skip-refused -o "$work/wordpress-db"
XDEBUG_MODE=off "$php" "$fixture" > "$work/want"
"$work/wordpress-db" > "$work/got"
diff -u "$work/want" "$work/got"
echo "phpfe: WordPress wpdb matches PHP"
