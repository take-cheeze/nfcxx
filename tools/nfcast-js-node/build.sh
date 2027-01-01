#!/bin/sh
# Builds nfcast-node: the nfcast-js engine (lib/ast/js) with the Node host in src/host.cpp.
# Needs libuv, OpenSSL (libcrypto) and http_parser development files:
#   apt-get install libuv1-dev libssl-dev libhttp-parser-dev
set -e
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
out="$here/build"
mkdir -p "$out/engine"
for f in "$repo"/lib/ast/js/*.cpp; do
  o="$out/engine/$(basename "$f" .cpp).o"
  if [ ! -f "$o" ] || [ "$f" -nt "$o" ]; then
    c++ -std=c++17 -O1 -I "$repo/lib/ast/js" -c "$f" -o "$o"
  fi
done
c++ -std=c++17 -O1 -I "$repo/lib/ast/js" "$here/src/host.cpp" "$out"/engine/*.o \
  -luv -lssl -lcrypto -lhttp_parser -ldl -o "$out/nfcast-node"
echo "built $out/nfcast-node"
