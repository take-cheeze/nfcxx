#!/usr/bin/env bash
# s3.sh TOOL...: binary caches in S3 buckets, and written over HTTP, for tests/nix/run.sh: s3.expected. s3-server.rb checks the signatures.
# Secrets are looked for in the messages, the buckets and the stores; a program "curl", whose arguments others could see, is not to be
# run. Run in a new, empty directory; needs openssl and Ruby. With STOCK=nix also both ways with stock Nix.
set -u
here=$(cd "$(dirname "$0")" && pwd)
T=$PWD
export HOME=$T/h NFCXX_NIX_STORE=$T/store; export NIX_CONF_DIR=$T/no-conf; mkdir no-conf; [ "$(uname -m)" = x86_64 ] || echo "system = x86_64-linux" > no-conf/nix.conf; unset XDG_CONFIG_HOME XDG_CACHE_HOME AWS_PROFILE AWS_ACCESS_KEY_ID AWS_SECRET_ACCESS_KEY AWS_SESSION_TOKEN; mkdir h h/.aws bin objects
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout key.pem -out cert.pem -days 30 -subj /CN=localhost \
  -addext subjectAltName=DNS:localhost 2>/dev/null
touch log
ruby "$here/s3-server.rb" objects cert.pem key.pem port log & server=$!
trap 'kill $server' EXIT
until [ -s port ] || ! kill -0 $server; do sleep 0.05; done
read -r port other < port
printf '#!/bin/sh\necho "curl $@" | tee -a %s >&2\nexit 2\n' "$T/arguments" > bin/curl; chmod +x bin/curl; : > arguments
export PATH=$T/bin:$PATH NIX_SSL_CERT_FILE=$T/cert.pem
TOOL=$1
plain() { sed -E "s|$T|DIR|g; s/$port/PORT/g; s/$other/OTHER/g; s/nar\/[0-9a-z]{52}/nar\/FILE/g; s/t-1:[^ ]*/KEY/"; }
at="region=eu-test-1&endpoint=localhost:$port"
try() { echo "\$ $*" | plain; : > log; "$TOOL" "$@" 2>&1 | tee -a messages | plain; LC_ALL=C sort log | uniq | plain; }
"$TOOL" key generate-secret --key-name t-1 > sec; "$TOOL" key convert-secret-to-public < sec > pub
echo text > one; p=$("$TOOL" store add-file one); mkdir tree; echo x > tree/x; q=$("$TOOL" store add-path tree)
own=(--option trusted-public-keys "$(cat pub)")
echo "no credentials"
try copy --to "s3://private?$at" $p
echo "from the environment"
export AWS_ACCESS_KEY_ID=AKTEST AWS_SECRET_ACCESS_KEY=SECRETkey/+1
try copy --to "s3://private?$at&compression=none&secret-key=$T/sec" $p $q
try copy --to "s3://private?$at" $p
NFCXX_NIX_STORE=$T/s1 try copy --from "s3://private?$at" $p
NFCXX_NIX_STORE=$T/s1 try "${own[@]}" copy --from "s3://private?$at" $q
NFCXX_NIX_STORE=$T/s1 try path-info $p $q
try copy --from "s3://private?$at" /nix/store/0123456789abcdfghijklmnpqrsvwxyz-none
echo "wrong"
AWS_SECRET_ACCESS_KEY=SECRETwrong try copy --to "s3://private?$at&compression=zstd" $q
NFCXX_NIX_STORE=$T/s6 try copy --from "s3://private?endpoint=localhost:$port" $p
AWS_SECRET_ACCESS_KEY= try copy --from "s3://private?$at" $p
echo "with a token; a redirect does not get it"
AWS_ACCESS_KEY_ID=AKTEMP AWS_SECRET_ACCESS_KEY=SECRETtemp AWS_SESSION_TOKEN=SECRETtoken try copy --to "s3://private?$at" $p
AWS_ACCESS_KEY_ID=AKTEMP AWS_SECRET_ACCESS_KEY=SECRETtemp AWS_SESSION_TOKEN=SECRETtoken try copy --to "s3://moved?$at" $p
unset AWS_ACCESS_KEY_ID AWS_SECRET_ACCESS_KEY
echo "from the files"
cat > h/.aws/config <<E
# comment
[default]
region = nowhere
[profile files]
output = json
aws_secret_access_key = SECREThidden
[profile temp]
credential_process = $T/bin/creds
[profile sso]
sso_session = x
[profile broken]
credential_process = echo SECREToutput
E
cat > h/.aws/credentials <<E
[files]
aws_access_key_id = AKTEST
aws_secret_access_key=SECRETkey/+1
E
printf '#!/bin/sh\necho %s\n' "'{\"Version\": 1, \"AccessKeyId\": \"AKTEMP\", \"SecretAccessKey\": \"SECRETtemp\", \"SessionToken\": \"SECRETtoken\"}'" > bin/creds; chmod +x bin/creds
for f in files temp sso broken none; do NFCXX_NIX_STORE=$T/s-$f try copy --from "s3://private?$at&profile=$f" $p; done
AWS_PROFILE=files NFCXX_NIX_STORE=$T/s2 try copy --from "s3://private?$at" $p
echo "a public bucket, as a substituter too"
cp -r objects/private objects/public
NFCXX_NIX_STORE=$T/s3 try copy --from "s3://public?$at" $p
NFCXX_NIX_STORE=$T/s4 try --option substituters "s3://nothing?$at s3://public?$at&priority=3" build $p --no-link --print-out-paths
echo "realisations"
cat > ca.nix <<'E'
derivation { name = "ca"; system = "x86_64-linux"; builder = "/bin/sh"; args = [ "-c" "echo ca > $out" ]; __contentAddressed = true; outputHashMode = "recursive"; outputHashAlgo = "sha256"; }
E
ca=(--extra-experimental-features ca-derivations)
AWS_PROFILE=files try "${ca[@]}" copy --to "s3://private?$at&secret-key=$T/sec" -f ca.nix
AWS_PROFILE=files NFCXX_NIX_STORE=$T/s8 try "${ca[@]}" "${own[@]}" --option substituters "s3://private?$at" build -f ca.nix --no-link --print-out-paths
echo "names"
for u in "s3://-x" "s3://a b" "s3://b/c" "s3://b?x=1" "s3://b?region=a/b" "s3://b?endpoint=h/x" "s3://b?scheme=file" "s3://b.c?addressing-style=virtual"; do try copy --from "$u" $p; done
echo "over HTTP"
try copy --to "https://localhost:$port/plain?compression=none" $p
printf "machine localhost\nlogin u\npassword SECRETword\n" > netrc; chmod 600 netrc
try --netrc-file "$T/netrc" copy --to "https://localhost:$port/plain?compression=none" $p
NFCXX_NIX_STORE=$T/s5 try copy --from "https://localhost:$port/plain" $p
echo "from one to the other"
AWS_PROFILE=files try --netrc-file "$T/netrc" copy --from "s3://private?$at" --to "https://localhost:$port/plain" $q
if [ -n "${STOCK:-}" ]; then
  echo "stock Nix"
  at="region=eu-test-1&endpoint=https://localhost:$port"   # stock needs the scheme when there is a port
  export AWS_ACCESS_KEY_ID=AKTEST AWS_SECRET_ACCESS_KEY=SECRETkey/+1
  X() { nix --extra-experimental-features "nix-command flakes" --option ssl-cert-file "$T/cert.pem" "$@" >stock.log 2>&1; echo "stock: $?"; [ -z "$(grep ^error stock.log)" ] || plain < stock.log; }
  X copy --store "local?root=$T/x1" "${own[@]}" --from "s3://private?$at" $p $q
  echo other > other; r=$("$TOOL" store add-file other)
  X copy --store "local?root=$T/store" --to "s3://stock?$at&secret-key=$T/sec" $q $r
  NFCXX_NIX_STORE=$T/s7 "$TOOL" "${own[@]}" copy --from "s3://stock?$at" $q $r 2>&1 | plain
  NFCXX_NIX_STORE=$T/s7 "$TOOL" path-info $q $r
  echo "end of stock"
fi
echo "secrets elsewhere: $(cat arguments messages | grep -c "SECRET[a-z]\|AKTE") $(grep -rl "SECRET[a-z]\|AKTE" store s[0-9] s-* objects h/.cache 2>/dev/null | wc -l)"
