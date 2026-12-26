#!/usr/bin/env bash
# nfcast-nix, the interpreter of the Nix language in lib/ast/nix (docs/notes/nfcast-nix.md), on its own: no store, no libraries. host.cpp
# checks values, what stays unevaluated, the host API, files, and several interpreters in one process. Nix's own language tests run in
# tests/nix/run.sh, on "nfcxx nix".
#   CXX (default c++) must know C++20
#   NFCXX_BACKEND="pathb gcc"  builds with nfcxx instead, once for each of its backends that is named (pathb needs scripts/setup-pathb.sh)
#   NFCAST_NIX_SANITIZE=1   builds with -fsanitize=address,undefined: also that nothing is leaked
#   NFCAST_NIX_FLAGS="..."  extra compiler flags, e.g. -m32
cd "$(dirname "$0")/../.."
CXX=${CXX:-c++}
flags=(-std=c++20 -O1 -g -Wall -Wextra -I lib/ast/nix)
[ "${NFCAST_NIX_SANITIZE:-0}" = 1 ] && export ASAN_OPTIONS=detect_stack_use_after_return=0:${ASAN_OPTIONS:-} && flags+=(-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
read -ra extra <<< "${NFCAST_NIX_FLAGS:-}"; flags+=("${extra[@]}")
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
srcs=(lib/ast/nix/*.cpp tests/nfcast-nix/host.cpp)
one() {   # DIR NAME CC...: builds with the compiler CC... and runs
  local d=$tmp/$1 name=$2 f o; shift 2
  mkdir -p "$d/files"
  for f in "${srcs[@]}"; do
    o=$d/$(basename "$f" .cpp).o
    # marked as failed until it has succeeded, so that a compiler that is killed counts
    touch "$o.failed"
    ("$@" -c "$f" -o "$o" > "$o.log" 2>&1 && rm "$o.failed") &
  done
  wait
  if ls "$d"/*.failed > /dev/null 2>&1; then echo "FAIL $name (build)"; cat "$d"/*.log | head -40; return 1; fi
  "$@" "$d"/*.o -pthread -o "$d/host" > "$d/link.log" 2>&1 || { echo "FAIL $name (link)"; head -40 "$d/link.log"; return 1; }
  if "$d/host" "$d/files" > "$d/out" 2>&1; then echo "ok   $name: $(tail -1 "$d/out")"
  else echo "FAIL $name"; head -60 "$d/out"; return 1; fi
}
[ -n "${NFCXX_BACKEND:-}" ] || { one host nfcast-nix "$CXX" "${flags[@]}"; exit; }
fail=0
for be in $NFCXX_BACKEND; do one "$be" "nfcast-nix [nfcxx, $be]" env NFCXX_BACKEND="$be" ./nfcxx -std=c++20 -I lib/ast/nix || fail=1; done
exit $fail
