#!/usr/bin/env bash
# Build the mruby RITE -> Path B IR producer used by bc2cpp.
# The build (a minute or two, one compiler; -O1, as tests/mrbbc/lower/build_lower.sh: -O2 takes more than twice as long and
# lowers no faster) is skipped when build/mrbbc/mrbbc_lower.stamp holds the digest of this build: the compiler's version, the
# flags and every file the sources read (c++ -MM). A build whose executable is the same bytes as the one there keeps that
# file, and its time: the compiled helpers built with it (scripts/setup-mrbbc-scripts.rb, whose freshness check compares
# times) stay fresh. FORCE=1 builds regardless.
#   --check: builds nothing; whether the one there is this checkout's build
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
work=$root/build/mrbbc
src=$root/tools/mrbbc
cxx=${CXX:-c++}
flags=(-std=c++17 -O1 -Wall -Wextra -Werror -Wno-missing-braces -I"$src") # (clang's -Wall has that one, gcc's has not)
srcs=("$src/mrb_rite.cpp" "$src/mrb_lower.cpp" "$src/mrbbc_lower_main.cpp")
mkdir -p "$work"
stamp=$work/mrbbc_lower.stamp
# the digest of the build, or nothing when a file it reads cannot be listed (then it always builds)
key=$({
  "$cxx" --version
  printf '%s\n' "${flags[@]}"
  "$cxx" "${flags[@]}" -MM "${srcs[@]}" | tr ' ' '\n' | grep -v -e ':$' -e '^\\$' -e '^$' | sort -u |
    while read -r f; do printf '%s\n' "$f"; cat "$f" || exit 1; done
} 2> /dev/null | sha256sum | cut -d' ' -f1) || key=
if [ -z "${FORCE:-}" ] && [ -n "$key" ] && [ -x "$work/mrbbc_lower" ] && [ "$(cat "$stamp" 2> /dev/null)" = "$key" ]; then
  echo "up to date: $work/mrbbc_lower"
  exit 0
fi
[ "${1:-}" != --check ] || exit 1
output=$work/mrbbc_lower.$$
trap 'rm -f "$output"' EXIT
rm -f "$stamp"
"$cxx" "${flags[@]}" "${srcs[@]}" -o "$output"
if cmp -s "$output" "$work/mrbbc_lower"; then
  rm -f "$output"
else
  mv "$output" "$work/mrbbc_lower"
fi
[ -z "$key" ] || echo "$key" > "$stamp"
echo "built: $work/mrbbc_lower"
