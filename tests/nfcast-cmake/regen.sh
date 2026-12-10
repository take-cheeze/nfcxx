#!/usr/bin/env bash
# Writes tests/nfcast-cmake/cases/*/expected.txt: what CMake (3.28 when they were written) prints on stderr configuring the
# case. Generate-step complaints are dropped (the cases declare targets without languages).
cd "$(dirname "$0")/cases"
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
for c in */; do
  c=${c%/}
  cmake -S "$c" -B "$tmp/$c" 2> "$tmp/$c.err" > /dev/null
  grep -v -e '^CMake Error: CMake can not determine linker language' -e '^CMake Generate step failed' "$tmp/$c.err" > "$c/expected.txt"
  echo "$c: $(wc -l < "$c/expected.txt") lines"
done
