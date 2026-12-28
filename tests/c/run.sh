#!/usr/bin/env bash
# C inputs: each tests/c/*.c with a "EXPECT: N" comment is compiled with nfcxx (no EDG) and its exit
# code compared. A .cpp with "// EXPECT: N" and "// SOURCES: a.cpp b.c" is a mixed C + C++ program.
# "XFAIL-qbe: reason" in a test marks a documented limit of the QBE backend; it must fail there and
# an unexpected pass is reported (XPASS, counted as failure so the marker gets removed).
# A "// GCC: a.c" line compiles a.c with the host gcc (not the backend under test) and links its object in: a test
# of an ABI between nfcxx's C and gcc's C (float16_abi_gcc.c).
# "// LONG-DOUBLE-16: reason" skips a test on Apple arm64, where long double is 8 bytes.
# "// ELF-ONLY: reason" skips a test on macOS (Mach-O, where the gcc backend is Apple clang): GNU C of ELF targets.
# "// X86-ONLY: reason" skips a test on every backend off x86-64; "// X86-ONLY-qbe: reason" only on that backend (the
# x87 long double and __float128 helpers of be/nfcxx_ldrt.c are x86-64 only).
#   NFCXX_BACKEND=gcc|qbe   (default: both)
cd "$(dirname "$0")/../.."
root=$PWD; dir=$root/tests/c
backends=${NFCXX_BACKEND:-"gcc"}
if [ -z "${NFCXX_BACKEND:-}" ] && [ "$(uname -s)" = Linux ]; then
  case $(uname -m) in x86_64|aarch64|arm64) backends="gcc pathb" ;; esac   # Path B is the default on Linux x86-64 and arm64
fi
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
jobs=$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 4)
mkdir -p "$tmp/res"
sed() { LC_ALL=C command sed "$@"; }   # (string_bytes.c is not UTF-8, and macOS's sed stops at such a byte)
pass=0; fail=0; xfail=0
idx=0; pids=()
for b in $backends; do
  for f in "$dir"/*.c "$dir"/*.cpp; do
    [ -e "$f" ] || continue
    want=$(sed -n 's/^[/ *]*EXPECT: *\([0-9]*\).*/\1/p' "$f" | head -1)
    [ -n "$want" ] || continue                       # helper source, not a test
    my_idx=$idx; idx=$((idx + 1))
    while [ "$(jobs -rp | wc -l)" -ge "$jobs" ]; do sleep 0.02; done
    # (a failure until the job has written its result: a job that is killed must not go unnoticed)
    echo "FAIL $b $(basename "$f"): the job ended without a result" > "$tmp/res/$my_idx.msg"; echo "0 1 0" > "$tmp/res/$my_idx.counts"
    (
      n=$(basename "$f")
      srcs=$(sed -n 's|^// SOURCES: *||p' "$f" | head -1); [ -n "$srcs" ] || srcs=$n
      xf=$(sed -n "s,^// XFAIL-$b: *,,p" "$f" | head -1)   # anchored: MACOS-XFAIL- is a different marker
      # MACOS-XFAIL-$b: a documented limit on macOS only (the test passes elsewhere, so it is not an XFAIL there).
      if [ "$(uname -s)" = Darwin ] && [ -z "$xf" ]; then xf=$(sed -n "s,^// MACOS-XFAIL-$b: *,,p" "$f" | head -1); fi
      # ARM64-XFAIL-$b: a documented limit on arm64 only (the test passes on x86-64, so it is not an XFAIL there).
      case $(uname -m) in aarch64|arm64) [ -n "$xf" ] || xf=$(sed -n "s,^// ARM64-XFAIL-$b: *,,p" "$f" | head -1) ;; esac
      x86only=$({ sed -n 's,^// X86-ONLY: *,,p' "$f"; sed -n "s,^// X86-ONLY-$b: *,,p" "$f"; } | head -1)
      if [ -n "$x86only" ] && [ "$(uname -m)" != x86_64 ]; then echo "skip $b $n (x86-64 only: $x86only)" > "$tmp/res/$my_idx.msg"; echo "0 0 0" > "$tmp/res/$my_idx.counts"; exit 0; fi
      elfonly=$(sed -n 's,^// ELF-ONLY: *,,p' "$f" | head -1)
      if [ -n "$elfonly" ] && [ "$(uname -s)" = Darwin ]; then echo "skip $b $n (ELF only: $elfonly)" > "$tmp/res/$my_idx.msg"; echo "0 0 0" > "$tmp/res/$my_idx.counts"; exit 0; fi
      ld16=$(sed -n 's,^// LONG-DOUBLE-16: *,,p' "$f" | head -1)
      if [ -n "$ld16" ] && [ "$(uname -s)-$(uname -m)" = Darwin-arm64 ]; then echo "skip $b $n (long double is 8 bytes here: $ld16)" > "$tmp/res/$my_idx.msg"; echo "0 0 0" > "$tmp/res/$my_idx.counts"; exit 0; fi
      files=(); for s in $srcs; do files+=("$dir/$s"); done
      for s in $(sed -n 's|^// GCC: *||p' "$f" | head -1); do
        if ! gcc -c -O2 -fwrapv "$dir/$s" -o "$tmp/gcc-$my_idx-$s.o"; then
          echo "FAIL $b $n: gcc could not compile $s" > "$tmp/res/$my_idx.msg"; echo "0 1 0" > "$tmp/res/$my_idx.counts"; exit 0
        fi
        files+=("$tmp/gcc-$my_idx-$s.o")
      done
      ok=1; why=""
      if ! out=$(NFCXX_BACKEND=$b "$root/nfcxx" -I"$dir" "${files[@]}" -o "$tmp/t-$my_idx" 2>&1); then
        why="build: $(grep -m1 -E 'error|undefined' <<<"$out" || head -1 <<<"$out")"; ok=0
      else
        "$tmp/t-$my_idx" >"$tmp/out-$my_idx" 2>&1; got=$?
        [ $got -eq "$want" ] || { why="want $want got $got"; ok=0; }
      fi
      if [ $ok = 1 ] && [ -z "$xf" ]; then echo "ok   $b $n" > "$tmp/res/$my_idx.msg"; echo "1 0 0" > "$tmp/res/$my_idx.counts"
      elif [ $ok = 0 ] && [ -n "$xf" ]; then echo "xfail $b $n: $xf [$why]" > "$tmp/res/$my_idx.msg"; echo "0 0 1" > "$tmp/res/$my_idx.counts"
      elif [ $ok = 1 ]; then echo "XPASS $b $n: remove the XFAIL-$b marker" > "$tmp/res/$my_idx.msg"; echo "0 1 0" > "$tmp/res/$my_idx.counts"
      else { echo "FAIL $b $n: $why"; [ ! -s "$tmp/out-$my_idx" ] || head -c 400 "$tmp/out-$my_idx" | sed "s/^/    | /"; } > "$tmp/res/$my_idx.msg"; echo "0 1 0" > "$tmp/res/$my_idx.counts"; fi
    ) &
    pids+=($!)
  done
done
for p in "${pids[@]}"; do wait "$p" 2>/dev/null || true; done
for ((i = 0; i < idx; i++)); do
  [ -f "$tmp/res/$i.msg" ] && cat "$tmp/res/$i.msg"
  read -r cp cf cx < "$tmp/res/$i.counts"
  pass=$((pass + cp)); fail=$((fail + cf)); xfail=$((xfail + cx))
done
echo "tests/c: $pass passed, $xfail xfail, $fail failed"
[ $fail -eq 0 ]
