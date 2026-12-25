#!/usr/bin/env bash
# tokens.sh TOOL...: which server gets which secret of access-tokens and netrc-file, for tests/nix/run.sh: tokens.expected. The requests
# are what token-server.rb saw. Secrets are looked for in the messages, the lock file and the store; a program "curl", whose arguments
# others could see, is not to be run. Run in a new, empty directory; needs openssl and Ruby.
set -u
here=$(cd "$(dirname "$0")" && pwd)
T=$PWD
export HOME=$T/h NFCXX_NIX_STORE=$T/store; export NIX_CONF_DIR=$T/no-conf; unset XDG_CONFIG_HOME XDG_CACHE_HOME; mkdir h r bin f g
export GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@example.org GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@example.org
export GIT_AUTHOR_DATE='2024-01-02T03:04:05Z' GIT_COMMITTER_DATE='2024-01-02T03:04:05Z'
(cd r; git init -q -b main; echo '{ outputs = _: { v = "private"; }; }' > flake.nix; git add .; git commit -qm 1; git archive --format=tar.gz --prefix=r-1/ -o ../r.tar.gz HEAD)
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -keyout key.pem -out cert.pem -days 30 -subj /CN=localhost \
  -addext subjectAltName=DNS:localhost 2>/dev/null
touch log
ruby "$here/token-server.rb" r.tar.gz cert.pem key.pem port log "$(git -C r rev-parse HEAD)" & server=$!
trap 'kill $server' EXIT
until [ -s port ] || ! kill -0 $server; do sleep 0.05; done
read -r port other < port
printf '#!/bin/sh\necho "curl $@" | tee -a %s >&2\nexit 2\n' "$T/arguments" > bin/curl; chmod +x bin/curl; : > arguments
export PATH=$T/bin:$PATH NIX_SSL_CERT_FILE=$T/cert.pem
plain() { sed -E "s|$T|DIR|g; s/$port/PORT/g; s/$other/OTHER/g; s/[0-9a-f]{40}/REV/g"; }
H=localhost:$port
# TOKENS REFERENCE: ? in it is ?host=
try() {
  echo "\$ [$1] $2" | plain
  : > log; NIX_CONFIG="access-tokens = $1" "$TOOL" flake prefetch --refresh "${2/\?/?host=$H}" 2>&1 | tee -a messages | grep -v "^fetching" | sed "s/ (hash.*//" | plain
  uniq log | plain
}
TOOL=$1
try "" "github:open/r?"
try "" "github:o/r?"
try "$H=SECRET1" "github:o/r?"
try "$H=SECRET1" "github:o/r/main?"
try "$H=SECRET1" "github:o/moved?"
try "$H=SECRET1" "github:o/around?"
try "$H=SECRET1" "github:o/file?"
try "$H=SECRET1" "github:o/loop?"
echo "the longest name"
try "$H=SECRET1 $H/o=SECRET2 $H/o/r3=SECRET3" "github:o/r?"
try "$H=SECRET1 $H/o=SECRET2 $H/o/r3=SECRET3" "github:o/r3?"
try "$H=SECRET1 $H/o=SECRET2 $H/o/r3=SECRET3" "github:other/r3?"
echo "for others"
try "localhost=SECRET1 github.com=SECRET2 other.localhost:$port=SECRET3 $H/oth=SECRET4" "github:o/r?"
echo "gitlab, sourcehut"
try "$H=OAuth2:SECRET1" "gitlab:o/r?"
try "$H=PAT:SECRET1" "gitlab:o/r?"
try "$H=PAT:SECRET1" "gitlab:o/moved?"
try "$H=OAuth2:SECRET1" "gitlab:o/moved?"
try "$H=SECRET1" "gitlab:open/r?"
try "$H=SECRET1" "sourcehut:~o/r?"
try "$H=SECRET1" "sourcehut:~o/moved?"
echo "not entries"
try "SECRET1 $H=SECRET=2" "github:o/r?"
echo "hosts"
one() { : > log; "$TOOL" "$@" 2>&1 | tee -a messages | grep -v "^fetching" | sed "s/ (hash.*//" | plain; plain < log; }
one flake prefetch --access-tokens "github.com=SECRET1 $H=SECRET2" "github:o/r?host=github.com@$H"
echo "where settings are"
mkdir -p h/.config/nix; echo "extra-access-tokens = $H=SECRET5" > h/.config/nix/secret.conf; echo "!include secret.conf" > h/.config/nix/nix.conf
echo "{ inputs.p.url = \"github:o/r?host=$H\"; inputs.q.url = \"gitlab:open/r?host=$H\"; inputs.t.url = \"https://$H/open/x.tar.gz\"; outputs = i: { v = i.p.v; }; }" > f/flake.nix
one eval --raw ./f#v --refresh --extra-access-tokens "$H/open=OAuth2:SECRET6" | LC_ALL=C sort
one flake prefetch --refresh "github:o/r?host=$H" --option access-tokens ""
echo "at the same time: locking, and what is locked"
echo "{ inputs.a.url = \"github:open/both1?host=$H\"; inputs.b.url = \"gitlab:open/both2?host=$H\"; outputs = _: { }; }" > g/flake.nix
one flake lock ./g | LC_ALL=C sort
export NFCXX_NIX_STORE=$T/store2
one flake prefetch-inputs ./g | LC_ALL=C sort
export NFCXX_NIX_STORE=$T/store
echo "netrc"
printf "machine localhost\nlogin u\npassword SECRET7\n" > netrc; chmod 600 netrc; : > h/.config/nix/nix.conf
one flake prefetch --refresh "https://$H/o/x.tar.gz" --option netrc-file "$T/netrc"
one eval --impure --expr "builtins.pathExists (builtins.fetchurl https://$H/o/y)" --netrc-file "$T/netrc"
one flake prefetch --refresh "https://$H/o/x.tar.gz" --netrc-file "$T/none"
one flake prefetch --refresh "https://$H/o/x.tar.gz" --netrc-file netrc
echo "secrets elsewhere: $(cat arguments messages f/flake.lock | grep -c "SECRET\|key=once\|$(printf u:SECRET7 | base64)") $(grep -rl "SECRET\|key=once" store store2 h/.cache 2>/dev/null | wc -l)"
