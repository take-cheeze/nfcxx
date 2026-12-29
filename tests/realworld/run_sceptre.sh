#!/usr/bin/env bash
# Real-world check: scept:re (joedzado/sceptre, MIT; one C++23 header) at a pinned upstream commit, built with
# nfcxx on the hosted path. The header compiles each pattern in one consteval pass (a parser, a Thompson
# program, a DFA and prefilter tables as constexpr data) and runs it with one shared engine, so its own
# tests/test.cpp checks the front end's constant evaluation (the tables are read back at run time, and five
# static_asserts read them at compile time) and the engine's 16-byte vector code. The test prints one line and
# exits 0. The source is cloned into build/realworld, not vendored.
#   NFCXX_BACKEND=gcc|pathb   (default: gcc pathb)
# The host g++ is no reference here: g++ 13 refuses the header (docs/notes/realworld.md).
cd "$(dirname "$0")/../.."
root=$PWD; work=$root/build/realworld
pin=0307f2367442756e474ace24989431bf93cb4338   # joedzado/sceptre main, 2026-12-28 (no tags yet)
src=$work/sceptre
if [ ! -d "$src/.git" ]; then
  mkdir -p "$src" && git -C "$src" init -q &&
    git -C "$src" remote add origin https://github.com/joedzado/sceptre || exit 1
fi
if [ "$(git -C "$src" rev-parse -q --verify "$pin^{commit}" 2>/dev/null)" != "$pin" ]; then
  git -C "$src" fetch -q --depth 1 origin "$pin" || { echo "SKIP sceptre: fetch failed"; exit 0; }
fi
git -C "$src" checkout -q "$pin" || { echo "FAIL sceptre: checkout $pin failed"; exit 1; }

backends=${NFCXX_BACKEND:-"gcc pathb"}
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
for b in $backends; do
  if ! out=$(NFCXX_BACKEND=$b "$root/nfcxx" -std=c++23 -I"$src/include" "$src/tests/test.cpp" -o "$tmp/t-$b" 2>&1); then
    echo "FAIL $b sceptre (build)"; grep -E -A3 "error|undefined reference" <<<"$out" | head -12; fail=1; continue
  fi
  # a Path B build that fell back to the gcc backend is no Path B result
  if [ "$b" = pathb ] && grep -q "Path B did not build" <<<"$out"; then
    echo "FAIL $b sceptre: fell back to the gcc backend"; grep "Path B did not build" <<<"$out" | head -3; fail=1; continue
  fi
  "$tmp/t-$b" > "$tmp/run-$b" 2>&1; got=$?
  if [ $got -eq 0 ] && [ "$(cat "$tmp/run-$b")" = "ALL SCEPTRE TESTS PASSED!" ]; then echo "ok   $b sceptre"; else
    echo "FAIL $b sceptre: exit $got"; tail -5 "$tmp/run-$b"; fail=1; fi
done
exit $fail
