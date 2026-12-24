#!/usr/bin/env bash
# Regenerates tests/nfcast-js/cases/*.out and once/*.out with Node.js (the reference nfcast-js is compared with). The committed outputs come
# from Node 22: error messages differ between versions. Each file runs as a classic script (not a CommonJS module), as
# nfcast-js runs it, with TZ=UTC (nfcast-js has no time zones). Run it only after checking by hand that a changed output is an intended one.
cd "$(dirname "$0")"
node=${NODE:-node}
for f in cases/*.js once/*.js; do
  (cd "$(dirname "$f")" && TZ=UTC "$node" -e 'require("vm").runInThisContext(require("fs").readFileSync(process.argv[1], "utf8"), { filename: process.argv[1] })' "$(basename "$f")") > "${f%.js}.out" || { echo "regen: $f failed under Node.js" >&2; exit 1; }
  echo "wrote ${f%.js}.out"
done
