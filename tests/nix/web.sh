#!/usr/bin/env bash
# web.sh TOOL...: downloads from a server that behaves badly (web-server.rb), for tests/nix/run.sh: web.expected. Run in a new, empty
# directory; needs Ruby.
set -u
here=$(cd "$(dirname "$0")" && pwd)
T=$PWD
export HOME=$T/h NFCXX_NIX_STORE=$T/store NIX_CONF_DIR=$T/no-conf no_proxy=127.0.0.1; unset XDG_CONFIG_HOME XDG_CACHE_HOME NIX_CONFIG; mkdir h bin cache
touch log
ruby "$here/web-server.rb" port log 2>/dev/null & server=$!
trap 'kill $server' EXIT
until [ -s port ] || ! kill -0 $server; do sleep 0.05; done
U=http://127.0.0.1:$(cat port)
printf '#!/bin/sh\necho "a program curl was run: $@" >&2\nexit 2\n' > bin/curl; chmod +x bin/curl; export PATH=$T/bin:$PATH
plain() { sed -E "s|$T|DIR|g; s|$U|URL|g; s|:${U##*:}/|:PORT/|g; s/after [0-9]+ ms/after N ms/"; }
TOOL=$1
get() { : > log; echo "\$ $*"; "$TOOL" eval --impure --raw --refresh "${@:2}" --expr "let s = builtins.readFile (builtins.fetchurl $U$1); in builtins.hashString \"sha256\" s + \" \" + toString (builtins.stringLength s)" 2>&1 | cut -c1-300 | plain; echo; cat log; }
get /good
get /empty
get /gone
get /to-good
get /to-file
get /around | uniq -c | sed 's/^ *//'
echo "again"
# these wait a second or more between their tries: at the same time, each with a store of its own and its part of the log
: > log; n=0
while read -r path more; do
  n=$((n + 1)); (get() { "$TOOL" eval --impure --raw --refresh $more --expr "let s = builtins.readFile (builtins.fetchurl $U$path); in builtins.hashString \"sha256\" s + \" \" + toString (builtins.stringLength s)" 2>&1 | plain; }
    NFCXX_NIX_STORE=$T/again-store$n get > again$n; echo >> again$n; grep -E " $path( |$)" log >> again$n) &
  echo "$path${more:+ $more}" > name$n
done <<< "/busy
/always-busy --download-attempts 2
/closes
/breaks
/breaks-no-range"
wait $(jobs -p | grep -vx $server)
for n in 1 2 3 4 5; do echo "\$ $(cat name$n)"; cat again$n; done
echo "nobody there"
"$TOOL" eval --impure --raw --download-attempts 1 --expr "builtins.fetchurl http://127.0.0.1:1/x" 2>&1 | plain
echo "no certificates"
"$TOOL" eval --impure --raw --download-attempts 1 --ssl-cert-file "$T/none" --expr "builtins.fetchurl https://127.0.0.1:${U##*:}/x" 2>&1 | plain
echo "archives that break off"
mkdir tree; seq 200000 > tree/numbers; echo x > tree/x
p=$("$TOOL" store add-path tree); "$TOOL" copy --to "file://$T/cache?compression=none" $p 2>&1 | plain
: > log; NFCXX_NIX_STORE=$T/s1 "$TOOL" copy --no-check-sigs --from $U $p 2>&1 | plain
sed -E 's/[0-9a-z]{52}/FILE/; s/bytes=[0-9]+/bytes=N/' log
NFCXX_NIX_STORE=$T/s1 "$TOOL" store verify --no-trust $p && echo "whole"
echo "the end"
# the download process ends with the command, also when that is killed; nothing of it keeps the output open
timeout 20 "$TOOL" eval --impure --raw --expr "builtins.fetchurl $U/silent" >/dev/null 2>&1 & c=$!
{ sleep 1; pkill -KILL -P $c; wait $c; } 2>/dev/null   # also what bash says of it, which can come before the wait
sleep 0.3; echo "left: $(pgrep -fc "^$TOOL .*$U/silent")"
