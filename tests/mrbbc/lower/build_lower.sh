#!/usr/bin/env bash
# The mrbbc lowerer the suites test (tools/mrbbc; tests/mrbbc/lower/run.sh, tests/nfcast-rb/run.sh) into OUTPUT: built at
# -O1 with warnings as errors (~30 s, mostly mrb_lower.cpp). A build that passed is kept in build/mrbbc/lower-test, named by
# a digest of the compiler's version, the flags and every file the sources read (c++ -MM); a later run on the same sources
# (CI runs the suites several times a job) copies it instead of compiling again. Entries older than a day are removed.
#
#   tests/mrbbc/lower/build_lower.sh OUTPUT
set -u
[ $# -eq 1 ] || { echo "usage: $0 OUTPUT" >&2; exit 2; }
out=$1
root=$(cd "$(dirname "$0")/../../.." && pwd)
src=$root/tools/mrbbc
flags=(-std=c++17 -O1 -Wall -Wextra -Werror -I"$src")
srcs=("$src/mrb_rite.cpp" "$src/mrb_lower.cpp" "$src/mrbbc_lower_main.cpp")
cache=
if deps=$(c++ "${flags[@]}" -MM "${srcs[@]}" 2> /dev/null); then
  files=()
  # shellcheck disable=SC2086
  for f in $(printf '%s\n' $deps | grep -v -e ':$' -e '^\\$' | sort -u); do files+=("$f"); done
  key=ok
  for f in "${files[@]}"; do [ -f "$f" ] || key=; done
  if [ -n "$key" ] && [ "${#files[@]}" -gt 0 ]; then
    key=$({ c++ --version; printf '%s\n' "${flags[@]}"; for f in "${files[@]}"; do printf '%s\n' "$f"; cat "$f"; done; } |
      sha256sum | cut -c1-32)
    cache=$root/build/mrbbc/lower-test/$key
  fi
fi
if [ -n "$cache" ] && [ -x "$cache" ]; then
  cp "$cache" "$out"
  exit
fi
# scripts/setup-mrbbc.sh's, where there is one of these sources: the same compiler, flags and files
if [ -z "${FORCE:-}" ] && env -u CXX "$root/scripts/setup-mrbbc.sh" --check > /dev/null 2>&1; then
  cp "$root/build/mrbbc/mrbbc_lower" "$out"
  exit
fi
c++ "${flags[@]}" -o "$out" "${srcs[@]}" || exit 1
if [ -n "$cache" ] && mkdir -p "${cache%/*}" 2> /dev/null; then
  find "${cache%/*}" -maxdepth 1 -type f -mmin +1440 -delete 2> /dev/null
  cp "$out" "$cache.$$" 2> /dev/null && mv -f "$cache.$$" "$cache"
fi
exit 0
