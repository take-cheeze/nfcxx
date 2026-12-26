#!/usr/bin/env bash
# nfceval: build the host test (tests/eval/host.cpp linked with lib/eval/nfceval.cpp as a second translation unit, and
# tests/eval/host_single.cpp, which #includes the library) with nfcxx and run it. The host
# compiles snippets with nfcxx at run time (NFCXX is left unset, so it finds ./nfcxx itself), on the same
# backend as the host. See docs/notes/eval.md.
#   NFCXX_BACKEND=gcc|qbe   (default: both)
# With the Path B backend the host also runs on the jit route (NFCEVAL_JIT=pathb: the snippets' IL compiled in process by
# build/pathb-jit/libpathb-jit.so, which scripts/pathb-jit.rb makes), and once more with the route's adaptive mode for every snippet
# (NFCEVAL_JIT_ADAPT=1).
cd "$(dirname "$0")/../.."
root=$PWD
backends=${NFCXX_BACKEND:-"gcc"}
if [ -z "${NFCXX_BACKEND:-}" ] && [ "$(uname -s)" = Linux ]; then
  case $(uname -m) in x86_64|aarch64|arm64) backends="pathb gcc" ;; esac   # Path B is the default on Linux x86-64 and arm64
fi
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
unset NFCXX NFCEVAL_JIT NFCEVAL_JIT_ADAPT
for be in $backends; do
  # driver: -shared builds a shared object from .c and .cpp inputs (the library builds on this)
  if out=$(NFCXX_BACKEND=$be ./nfcxx -shared tests/eval/probe.c -o "$tmp/probe-c-$be.so" 2>&1 &&
           NFCXX_BACKEND=$be ./nfcxx -shared tests/eval/probe.cpp -o "$tmp/probe-cpp-$be.so" 2>&1 &&
           NFCXX_BACKEND=$be ./nfcxx tests/eval/probe_main.cpp -o "$tmp/probe-main-$be" 2>&1) &&
     "$tmp/probe-main-$be" "$tmp/probe-c-$be.so" "$tmp/probe-cpp-$be.so"; then
    echo "ok   $be nfcxx -shared (C and C++)"
  else
    echo "FAIL $be nfcxx -shared"; head -10 <<<"$out"; fail=1
  fi
  routes=so
  if [ "$be" = pathb ]; then
    if out=$(ruby scripts/pathb-jit.rb --quiet 2>&1); then routes="so jit"
    else echo "FAIL $be eval (jit route): scripts/pathb-jit.rb"; tail -5 <<<"$out"; fail=1; fi
  fi
  # The host and the library are separate translation units (both use std::string), linked together; then
  # the same host with the library #included into its translation unit (tests/eval/host_single.cpp).
  for variant in multi single; do
    if [ $variant = multi ]; then srcs=(tests/eval/host.cpp lib/eval/nfceval.cpp); else srcs=(tests/eval/host_single.cpp); fi
    if ! out=$(NFCXX_BACKEND=$be ./nfcxx -I lib/eval -I tests/eval -rdynamic "${srcs[@]}" -o "$tmp/host-$be" 2>&1); then
      echo "FAIL $be eval $variant TU (host build)"; head -10 <<<"$out"; fail=1; continue
    fi
    [ "$routes" != "so jit" ] || [ $variant != multi ] || routes="so jit adapt"
    for route in $routes; do
      jit=; [ "$route" = so ] || jit=pathb
      adapt=; [ "$route" != adapt ] || adapt=1
      if out=$(NFCXX_BACKEND=$be NFCEVAL_JIT=$jit NFCEVAL_JIT_ADAPT=$adapt NFCEVAL_CACHE="$tmp/cache-$be-$route" "$tmp/host-$be" "$root/tests/eval" 2>&1); then
        echo "ok   $be eval ($variant TU, $route): $(tail -1 <<<"$out")"
      else
        echo "FAIL $be eval ($variant TU, $route)"; head -30 <<<"$out"; fail=1
      fi
    done
    [ "$routes" != "so jit adapt" ] || routes="so jit"
    rm -f "$tmp/host-$be"
  done
done
exit $fail
