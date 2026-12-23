#!/usr/bin/env bash
# Freestanding library tests: compile each tests/lib/*.cpp with `nfcxx --freestanding` (headers from lib/ only)
# and compare the exit code with `// EXPECT: N`. Runs gcc and pathb (on x86-64 and aarch64 Linux, arm64 macOS) unless NFCXX_BACKEND is set.
# Header lines (first lines of a test):
#   // XFAIL-qbe: <reason>   known failure on the qbe backend (compile or run); reported as xfail.
#   // XFAIL-gcc: <reason>   same for the gcc backend (XFAIL-pathb for Path B). An XFAIL that passes is a failure (remove the marker).
cd "$(dirname "$0")/../.."
# Path B takes freestanding programs on x86-64 and aarch64 Linux and arm64 macOS (docs/notes/freestanding.md).
backends=${NFCXX_BACKEND:-"pathb gcc"}
if [ -z "${NFCXX_BACKEND:-}" ]; then
  case $(uname -s)-$(uname -m) in Linux-x86_64|Linux-aarch64|Linux-arm64|Darwin-arm64) backends="gcc pathb" ;; esac   # Path B is the product here; qbe stays for the other hosts
fi
# Path B needs its harness (scripts/setup-pathb.sh). Without it the column is skipped, and said so; NFCXX_BACKEND=pathb asks for it, so it fails.
if [ -z "${NFCXX_BACKEND:-}" ] && [ ! -x "${PATHB_CPFE:-build/pathb/cmake/bin/cpfe}" ]; then
  case $backends in *pathb*) backends=${backends% pathb}; echo "skip  pathb (no Path B harness: scripts/setup-pathb.sh)" ;; esac
fi
fail=0; tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
jobs=$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)
mkdir -p "$tmp/res"
idx=0; pids=()
for be in $backends; do
  for f in tests/lib/*.cpp; do
    my_idx=$idx; idx=$((idx + 1))
    while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do sleep 0.02; done
    # (a failure until the job has written its result: a job that is killed must not go unnoticed)
    echo "FAIL  $be $(basename "$f" .cpp): the job ended without a result" > "$tmp/res/$my_idx.msg"; echo 1 > "$tmp/res/$my_idx.fail"
    (
      name=$(basename "$f" .cpp)
      want=$(sed -n 's,^// EXPECT: *\(-*[0-9]*\).*,\1,p' "$f" | head -1)
      xfail=$(sed -n "s,^// XFAIL-$be: *\(.*\),\1,p" "$f" | head -1)
      x86only=$(sed -n "s,^// X86-ONLY-$be: *\(.*\),\1,p" "$f" | head -1)
      if [ -n "$x86only" ] && [ "$(uname -m)" != x86_64 ]; then
        echo "skip  $be $name (x86-64 only: $x86only)" > "$tmp/res/$my_idx.msg"; echo 0 > "$tmp/res/$my_idx.fail"; exit 0
      fi
      if ./nfcxx --freestanding --backend="$be" "$f" -o "$tmp/t-$my_idx" 2>"$tmp/err-$my_idx"; then
        "$tmp/t-$my_idx" >/dev/null 2>"$tmp/run.err-$my_idx"; got=$?
        if [ $((got & 255)) -eq $((want & 255)) ]; then st=ok; else st=FAIL; fi
      else
        got=compile; st=FAIL
      fi
      if [ -n "$xfail" ]; then
        if [ "$st" = ok ]; then echo "XPASS $be $name (remove the XFAIL-$be marker)" > "$tmp/res/$my_idx.msg"; echo 1 > "$tmp/res/$my_idx.fail"
        else echo "xfail $be $name: $xfail" > "$tmp/res/$my_idx.msg"; echo 0 > "$tmp/res/$my_idx.fail"; fi
        exit 0
      fi
      if [ "$st" = ok ]; then
        echo "ok    $be $name" > "$tmp/res/$my_idx.msg"; echo 0 > "$tmp/res/$my_idx.fail"
      else
        { echo "FAIL  $be $name: want $want got $got"; head -4 "$tmp/err-$my_idx"; } > "$tmp/res/$my_idx.msg"; echo 1 > "$tmp/res/$my_idx.fail"
      fi
    ) &
    pids+=($!)
  done
done
for p in "${pids[@]}"; do wait "$p" 2>/dev/null || true; done
for ((i = 0; i < idx; i++)); do
  [ -f "$tmp/res/$i.msg" ] && cat "$tmp/res/$i.msg"
  [ -f "$tmp/res/$i.fail" ] && [ "$(cat "$tmp/res/$i.fail")" = 1 ] && fail=1
done
exit $fail
