#!/bin/sh
# Runs each test under Node 22 and under nfcast-node and compares stdout. Needs both binaries; the app tests
# take their packages from NFCAST_NM (default: the npm 10 copy shipped with Node, next to the node binary).
here=$(cd "$(dirname "$0")" && pwd)
node_bin=${NODE:-$(command -v node)}
host=${NFCAST_HOST:-$here/build/nfcast-node}
prelude=$here/src/prelude.js
export NFCAST_NM=${NFCAST_NM:-$(dirname "$node_bin")/../lib/node_modules/npm/node_modules}
pass=0; fail=0
# a throwaway self-signed certificate for localhost, made here so that no key is committed
mkdir -p "$here/tests/tls/work"
[ -f "$here/tests/tls/work/cert.pem" ] || openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout "$here/tests/tls/work/key.pem" -out "$here/tests/tls/work/cert.pem" -days 3650 -subj /CN=localhost -addext "subjectAltName=DNS:localhost,IP:127.0.0.1" 2>/dev/null
check() { # dir, file
  (cd "$here/tests/$1" && "$node_bin" "$2" > /tmp/nfcast-n.$$ 2>&1; "$host" "$prelude" "$2" > /tmp/nfcast-f.$$ 2>&1)
  if cmp -s /tmp/nfcast-n.$$ /tmp/nfcast-f.$$; then pass=$((pass+1)); echo "ok    $1/$2"
  else fail=$((fail+1)); echo "FAIL  $1/$2"; diff /tmp/nfcast-n.$$ /tmp/nfcast-f.$$ | head -5; fi
  rm -f /tmp/nfcast-n.$$ /tmp/nfcast-f.$$
}
check app app.js
check app app2.js
check esm main.mjs
check esm main_cjs.js
check ut t_url.js
check ut t_util.js
check sm t_sm.js
check io t_io.js
check bt t_buf.js
check cr t_cr.js
check as t_as.js
check zl t_zl.js
check cp t_cp.js
check net t_net.js
check net t_http.js
check resolve t_resolve.js
check qs t_qs.js
check v8 t_v8.js
check vm t_vm.js
check tls t_tls.js
check dns t_dns.js
check nodeio t_misc.js
# readline and its interface stub: Node needs a real input stream, so this one is compared with a checked-in file
(cd "$here/tests/nodeio" && "$host" "$prelude" t_readline_stub.js > /tmp/nfcast-f.$ 2>&1)
if cmp -s "$here/tests/nodeio/expect_readline.txt" /tmp/nfcast-f.$; then pass=$((pass+1)); echo "ok    nodeio/t_readline_stub.js"
else fail=$((fail+1)); echo "FAIL  nodeio/t_readline_stub.js"; fi
rm -f /tmp/nfcast-f.$
# http_parser: the reader's output against a hand-written parse of the same request
(cd "$here/tests/zl" && "$node_bin" expect_http.js > /tmp/nfcast-n.$$ && "$host" "$prelude" t_http.js > /tmp/nfcast-f.$$ 2>&1)
if cmp -s /tmp/nfcast-n.$$ /tmp/nfcast-f.$$; then pass=$((pass+1)); echo "ok    zl/t_http.js"
else fail=$((fail+1)); echo "FAIL  zl/t_http.js"; fi
rm -f /tmp/nfcast-n.$$ /tmp/nfcast-f.$$
# readline reads stdin: each test gets its own input file
checkin() { # dir, file, input
  (cd "$here/tests/$1" && "$node_bin" "$2" < "$3" > /tmp/nfcast-n.$$ 2>&1; "$host" "$prelude" "$2" < "$3" > /tmp/nfcast-f.$$ 2>&1)
  if cmp -s /tmp/nfcast-n.$$ /tmp/nfcast-f.$$; then pass=$((pass+1)); echo "ok    $1/$2"
  else fail=$((fail+1)); echo "FAIL  $1/$2"; diff /tmp/nfcast-n.$$ /tmp/nfcast-f.$$ | head -5; fi
  rm -f /tmp/nfcast-n.$$ /tmp/nfcast-f.$$
}
checkin readline t_rl.js input.txt
checkin readline t_rl_iter.js input2.txt
echo "passed $pass, failed $fail"
[ "$fail" -eq 0 ]
