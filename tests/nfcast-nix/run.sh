#!/usr/bin/env bash
# nfcast-nix, the interpreter of the Nix language in lib/ast/nix (docs/notes/nfcast-nix.md), on its own: no store, no libraries. host.cpp
# checks values, what stays unevaluated, the host API, files, and several interpreters in one process. Nix's own language tests run in
# tests/nix/run.sh, on "nfcxx nix".
#   CXX (default c++) must know C++20
#   NFCAST_NIX_SANITIZE=1   builds with -fsanitize=address,undefined: also that nothing is leaked
#   NFCAST_NIX_FLAGS="..."  extra compiler flags, e.g. -m32
cd "$(dirname "$0")/../.."
CXX=${CXX:-c++}
flags=(-std=c++20 -O1 -g -Wall -Wextra -I lib/ast/nix)
[ "${NFCAST_NIX_SANITIZE:-0}" = 1 ] && flags+=(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
read -ra extra <<< "${NFCAST_NIX_FLAGS:-}"; flags+=("${extra[@]}")
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/files"
for f in lib/ast/nix/*.cpp tests/nfcast-nix/host.cpp; do
  o=$tmp/$(basename "$f" .cpp).o
  ("$CXX" "${flags[@]}" -c "$f" -o "$o" > "$o.log" 2>&1 || touch "$o.failed") &
done
wait
if ls "$tmp"/*.failed > /dev/null 2>&1; then echo "FAIL nfcast-nix (build)"; cat "$tmp"/*.log | head -40; exit 1; fi
"$CXX" "${flags[@]}" "$tmp"/*.o -pthread -o "$tmp/host" || { echo "FAIL nfcast-nix (link)"; exit 1; }
if "$tmp/host" "$tmp/files" > "$tmp/out" 2>&1; then echo "ok   nfcast-nix: $(tail -1 "$tmp/out")"
else echo "FAIL nfcast-nix"; head -60 "$tmp/out"; exit 1; fi
