#!/usr/bin/env bash
# nfcpoly from Rust (lib/poly/rust, over the C API of lib/poly/nfcpoly.h): the crate and tests/poly/rust/main.rs are built by
# rustc into a static library, the C++ side (nfcpoly.cpp, nfcpoly_c.cpp, the nfcast backend) by nfcxx, and nfcxx links the
# program. Skipped (exit 77) without rustc. See docs/notes/poly.md, "The C API".
#   NFCXX_BACKEND=pathb|gcc   (default: both)
cd "$(dirname "$0")/../../.."
command -v rustc >/dev/null || { echo "SKIP poly/rust: no rustc"; exit 77; }
backends=${NFCXX_BACKEND:-"pathb gcc"}
astsrcs=(lib/ast/nfcast_core.cpp lib/ast/nfcast_ops.cpp lib/ast/nfcast_parse.cpp lib/ast/nfcast_nodes.cpp lib/ast/nfcast_lib.cpp lib/ast/nfcast_tier.cpp lib/ast/nfcast_jit.cpp lib/ast/nfcast_jitprof.cpp lib/ast/nfcast_bytecode.cpp tools/lua54bc/lua54_chunk.cpp)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
rustc --edition 2021 -O -C panic=abort --crate-type=rlib --crate-name nfcpoly lib/poly/rust/src/lib.rs -o "$tmp/libnfcpoly.rlib" || { echo "FAIL poly/rust (crate)"; exit 1; }
rustc --edition 2021 -O -C panic=abort --crate-type=staticlib --crate-name polytest --extern nfcpoly="$tmp/libnfcpoly.rlib" \
  tests/poly/rust/main.rs -o "$tmp/libpolytest.a" || { echo "FAIL poly/rust (test)"; exit 1; }
fail=0
for be in $backends; do
  objs=(); pids=()
  for f in lib/poly/nfcpoly.cpp lib/poly/nfcpoly_c.cpp lib/poly/nfcpoly_ast.cpp "${astsrcs[@]}" tests/poly/rust/main.c; do
    o="$tmp/$be-$(printf '%s' "$f" | tr '/' '_').o"; objs+=("$o")
    drv=./nfcxx; case $f in *.c) drv=./nfcc ;; esac
    (NFCXX_BACKEND=$be $drv -c -I lib/poly -I lib/ast "$f" -o "$o" > "$o.log" 2>&1) & pids+=($!)
  done
  bad=0; for p in "${pids[@]}"; do wait "$p" || bad=1; done
  if [ $bad = 1 ]; then echo "FAIL $be poly/rust (compile)"; cat "$tmp"/$be-*.log | head -30; fail=1; continue; fi
  if ! out=$(NFCXX_BACKEND=$be ./nfcxx "${objs[@]}" "$tmp/libpolytest.a" -lpthread -ldl -lm -o "$tmp/rust-$be" 2>&1); then
    echo "FAIL $be poly/rust (link)"; head -30 <<<"$out"; fail=1; continue
  fi
  if out=$("$tmp/rust-$be" ast 2>&1); then echo "ok   $be poly/rust: $(tail -1 <<<"$out")"
  else echo "FAIL $be poly/rust"; head -40 <<<"$out"; fail=1; fi
done
exit $fail
