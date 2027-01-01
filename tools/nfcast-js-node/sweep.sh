#!/bin/sh
# Loads each package of sweep/pkgs.txt under nfcast-node and prints OK or the error, one line per package.
# Usage: sweep.sh [node_modules dir]   (default: the npm 10 copy shipped with Node)
here=$(cd "$(dirname "$0")" && pwd)
host=${NFCAST_HOST:-$here/build/nfcast-node}
nm=${1:-$(dirname "$(command -v node)")/../lib/node_modules/npm/node_modules}
tmp=$(mktemp -d)
while read -r name; do
  printf "try { require('%s/%s'); console.log('OK'); } catch (e) { console.log('FAIL ' + e.message); }\n" "$nm" "$name" > "$tmp/entry.js"
  r=$(cd "$tmp" && timeout 30 "$host" "$here/src/prelude.js" entry.js 2>&1 | head -c 300 | tr '\n' ' ')
  echo "$name | $r"
done < "$here/sweep/pkgs.txt"
rm -rf "$tmp"
