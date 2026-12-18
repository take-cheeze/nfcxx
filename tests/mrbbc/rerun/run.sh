#!/usr/bin/env bash
# A program lowered with its symbol names (--sym-names) and run three times in one process: every run prints the same
# line. The C backend: QBE is not needed.
#
#   tests/mrbbc/rerun/run.sh
set -eu
dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$dir/../../.." && pwd)
rt=$root/tests/mrbbc/runtime
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"$root/tests/mrbbc/lower/build_lower.sh" "$work/lower"
cc=${CC:-cc}
"$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb" -o "$work/p.rite" "$dir/p.rb"
"$work/lower" --sym-names "$work/p.rite" > "$work/p.ir"
ruby "$root/scripts/pathb-c-emit.rb" "$work/p.ir" > "$work/p.c"
$cc -std=gnu99 -O1 -w -DMRBBC_VALUE=8 -DMRBBC_NO_REGEXP=1 -I"$rt" -o "$work/p" "$work/p.c" "$dir/driver.c" "$rt/mrbrt.c" -lm
got=$("$work/p")
want=$(printf '[13, :alpha, 3]\n%.0s' 1 2 3)
if [ "$got" != "$want" ]; then
  printf 'rerun: got\n%s\nwant\n%s\n' "$got" "$want" >&2
  exit 1
fi
echo "rerun: ok"
