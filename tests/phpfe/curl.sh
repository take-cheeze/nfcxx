#!/usr/bin/env bash
# Compare certificate-verified loopback HTTPS with PHP's cURL extension.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
php=${PHP:-php}
work=$(mktemp -d)
pid=
trap 'if [[ -n $pid ]]; then kill "$pid" 2>/dev/null || true; wait "$pid" 2>/dev/null || true; fi; rm -rf "$work"' EXIT
openssl req -x509 -newkey rsa:2048 -nodes -days 1 -subj /CN=localhost \
  -addext subjectAltName=DNS:localhost -keyout "$work/key.pem" -out "$work/cert.pem" 2>/dev/null
python3 "$root/tests/phpfe/curl/https.py" "$work/cert.pem" "$work/key.pem" > "$work/port" 2>"$work/server.log" &
pid=$!
for _ in {1..50}; do
  [[ -s $work/port ]] && break
  kill -0 "$pid" 2>/dev/null || { cat "$work/server.log" >&2; exit 1; }
  sleep 0.1
done
read -r port < "$work/port"
args=("https://localhost:$port" "$work/cert.pem")
fixture=$root/tests/phpfe/curl/query.php
XDEBUG_MODE=off "$php" "$fixture" "${args[@]}" > "$work/want"
for mode in plain --unbox; do
  flags=()
  if [[ $mode != plain ]]; then flags+=("$mode"); fi
  "$root/scripts/php-build.sh" "$fixture" "${flags[@]}" -o "$work/compiled"
  "$work/compiled" "${args[@]}" > "$work/got"
  diff -u "$work/want" "$work/got"
done
echo "phpfe: cURL matches PHP over certificate-verified HTTPS in normal and unboxed builds"
