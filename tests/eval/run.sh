#!/usr/bin/env bash
# nfceval: build the host test (tests/eval/host.cpp linked with lib/eval/nfceval.cpp as a second translation unit, and
# tests/eval/host_single.cpp, which #includes the library) with nfcxx and run it. The host
# compiles snippets with nfcxx at run time (NFCXX is left unset, so it finds ./nfcxx itself), on the same
# backend as the host. See docs/notes/eval.md.
#   NFCXX_BACKEND=gcc|qbe   (default: both)
# With the Path B backend the host also runs on the qbemir route (NFCEVAL_JIT=qbemir: the snippets' IL compiled in process by
# build/qbe-mir/libqbemir.so), when scripts/setup-qbe-mir.sh has built it; otherwise that run is reported as skipped.
cd "$(dirname "$0")/../.."
root=$PWD
backends=${NFCXX_BACKEND:-"gcc"}
if [ -z "${NFCXX_BACKEND:-}" ] && [ "$(uname -s)" = Linux ]; then
  case $(uname -m) in x86_64|aarch64|arm64) backends="pathb gcc" ;; esac   # Path B is the default on Linux x86-64 and arm64
fi
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
unset NFCXX NFCEVAL_JIT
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
    if [ -f build/qbe-mir/libqbemir.so ] && { [ "$(uname -m)" = x86_64 ] || [ "$(uname -m)" = aarch64 ] || [ "$(uname -m)" = arm64 ]; }; then routes="so qbemir"
    else echo "skip $be eval (qbemir route): no build/qbe-mir/libqbemir.so (scripts/setup-qbe-mir.sh)"; fi
  fi
  # The host and the library are separate translation units (both use std::string), linked together; then
  # the same host with the library #included into its translation unit (tests/eval/host_single.cpp).
  for variant in multi single; do
    if [ $variant = multi ]; then srcs=(tests/eval/host.cpp lib/eval/nfceval.cpp); else srcs=(tests/eval/host_single.cpp); fi
    if ! out=$(NFCXX_BACKEND=$be ./nfcxx -I lib/eval -I tests/eval -rdynamic "${srcs[@]}" -o "$tmp/host-$be" 2>&1); then
      echo "FAIL $be eval $variant TU (host build)"; head -10 <<<"$out"; fail=1; continue
    fi
    for route in $routes; do
      jit=; [ "$route" = qbemir ] && jit=qbemir
      if out=$(NFCXX_BACKEND=$be NFCEVAL_JIT=$jit NFCEVAL_CACHE="$tmp/cache-$be-$route" "$tmp/host-$be" "$root/tests/eval" 2>&1); then
        echo "ok   $be eval ($variant TU, $route): $(tail -1 <<<"$out")"
      else
        echo "FAIL $be eval ($variant TU, $route)"; head -30 <<<"$out"; fail=1
      fi
    done
    rm -f "$tmp/host-$be"
  done
done
exit $fail
