#!/usr/bin/env bash
# The loop vectorizer of the QBE back end (on by default on amd64 Linux, 3rd/qbe doc/vectorize.md): each
# tests/vectorize/*.cpp is built with the default and with -fno-tree-vectorize. Both builds must print their check
# (exit 0), and the default one must contain packed SSE instructions that the plain one does not. amd64 Linux only
# (the pass is for amd64_sysv); other hosts skip. Then the same with Path B's own code generator (tools/x64cg), and through
# NFCXX_BACKEND, a route of the driver of its own.
cd "$(dirname "$0")/../.."
if [ "$(uname -s)" != Linux ] || [ "$(uname -m)" != x86_64 ]; then
  echo "tests/vectorize: skipped (amd64 Linux only)"; exit 0
fi
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
packed() { objdump -d "$1" | grep -c 'addps\|addpd\|mulps\|mulpd\|movups\|paddd'; }
for way in "" NFCXX_PATHB_CODEGEN=x64 NFCXX_BACKEND=pathb; do
for f in tests/vectorize/*.cpp; do
  name=$(basename "$f" .cpp)${way:+.${way#*=}}
  env $way ./nfcxx --backend=pathb "$f" -o "$tmp/$name.vec" >"$tmp/$name.vec.log" 2>&1 || { echo "FAIL $name: default build"; tail -5 "$tmp/$name.vec.log"; fail=1; continue; }
  env $way ./nfcxx --backend=pathb -fno-tree-vectorize "$f" -o "$tmp/$name.plain" >"$tmp/$name.plain.log" 2>&1 || { echo "FAIL $name: build with -fno-tree-vectorize"; tail -5 "$tmp/$name.plain.log"; fail=1; continue; }
  "$tmp/$name.vec" >"$tmp/$name.vec.out" 2>&1 || { echo "FAIL $name: vectorized program"; cat "$tmp/$name.vec.out"; fail=1; continue; }
  "$tmp/$name.plain" >"$tmp/$name.plain.out" 2>&1 || { echo "FAIL $name: plain program"; cat "$tmp/$name.plain.out"; fail=1; continue; }
  v=$(packed "$tmp/$name.vec"); p=$(packed "$tmp/$name.plain")
  if [ "$v" -gt "$p" ]; then
    echo "ok   $name (packed SSE instructions: $p plain, $v vectorized)"
  else
    echo "FAIL $name: the default vectorizer added no packed SSE instructions ($p plain, $v vectorized)"; fail=1
  fi
done
done
exit $fail
