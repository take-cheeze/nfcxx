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
for d in 'std::string s{-58, 300, 109};' 'int i{2.5};' 'unsigned u{-1};'; do
  printf '#include <string>\n%s\n' "$d" > "$tmp/e.cpp"
  # (the messages are wrapped, where depends on the length of the path)
  if ! "$root/nfcxx" -c "$tmp/e.cpp" -o "$tmp/o" > "$tmp/log" 2>&1 && tr -d ' \n' < "$tmp/log" | grep -q 'error:invalidnarrowingconversion' &&
     "$root/nfcxx" -Wno-narrowing -c "$tmp/e.cpp" -o "$tmp/o" 2> /dev/null; then echo "ok   an error without the option: $d"
  else echo "FAIL an error without the option: $d"; tail -5 "$tmp/log"; fail=1; fi
done
exit $fail
