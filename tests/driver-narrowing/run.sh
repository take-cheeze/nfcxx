#!/usr/bin/env bash
# With -Wno-narrowing a narrowing conversion in braces is no error, also for a constant that does not fit (yaml-cpp's tests on arm64, where
# char is unsigned). Without the option those are errors.
cd "$(dirname "$0")" || exit 1
root=$PWD/../.. fail=0
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
export NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=none
for f in -Wno-narrowing "-Wno-narrowing -funsigned-char"; do
  got=$("$root/nfcxx" $f narrow.cpp -o "$tmp/t" 2> "$tmp/log" && "$tmp/t")
  if [ "$got" = "198 44 3 44 2 4294967295 16777216.0 255" ]; then echo "ok   $f"; else echo "FAIL $f: $got"; tail -5 "$tmp/log"; fail=1; fi
done
"$root/nfcxx" -c narrow.cpp -o "$tmp/o" > "$tmp/log" 2>&1; rc=$?
got=$(sed -n 's/.*narrow.cpp", line \([0-9]*\): error:.*/\1/p' "$tmp/log" | tr '\n' ' ')
if [ $rc != 0 ] && [ "$got" = "3 5 6 " ]; then echo "ok   no option: errors"; else echo "FAIL no option: exit status $rc, errors in lines $got"; fail=1; fi
exit $fail
