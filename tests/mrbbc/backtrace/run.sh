#!/usr/bin/env bash
# Backtrace of an uncaught error (mrbbc_lower --source-positions with a runtime built with MRBBC_SOURCE_POSITIONS=1): a
# two-file program (a.rb, b.rb) fails in a block of an inherited method; the stderr after the first line (which keeps the
# format the lower rterr tests read) names each live frame as "from Owner#method file:line" ("Owner.method" for a class
# method, "block in Owner" for a block, <main> and <class:Name>), innermost first, and MRBBC_BACKTRACE=1 also prints a rescued
# error's frames when it is raised. The C backend: QBE is not needed.
#
#   tests/mrbbc/backtrace/run.sh
set -eu
dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$dir/../../.." && pwd)
rt=$root/tests/mrbbc/runtime
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
onig_out=$("$rt/naraku.sh") || exit 1
onig_inc=$(printf '%s\n' "$onig_out" | sed -n 1p)
onig_lib=$(printf '%s\n' "$onig_out" | sed -n 2p)
"$root/tests/mrbbc/lower/build_lower.sh" "$work/lower"
cc=${CC:-cc}
flags="-DMRBBC_VALUE=8 -DMRBBC_SOURCE_POSITIONS=1"
(cd "$dir" && "$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb" -g -o "$work/p.rite" a.rb b.rb)
"$work/lower" --source-positions "$work/p.rite" > "$work/p.ir"
ruby "$root/scripts/pathb-c-emit.rb" "$work/p.ir" > "$work/p.c"
$cc -std=gnu99 -O1 -w $flags -I"$rt" -I"$onig_inc" -c "$rt/mrbrt.c" -o "$work/rt.o"
$cc -std=gnu99 -O1 -w $flags -I"$rt" -c "$rt/driver.c" -o "$work/drv.o"
$cc -std=c99 -O1 -w $flags -I"$rt" -c "$work/p.c" -o "$work/p.o"
$cc -o "$work/p" "$work/p.o" "$work/rt.o" "$work/drv.o" "$onig_lib" -lm
for mode in default every; do
  status=0
  if [ $mode = every ]; then MRBBC_BACKTRACE=1 "$work/p" > "$work/out" 2> "$work/err" || status=$?
  else "$work/p" > "$work/out" 2> "$work/err" || status=$?; fi
  [ "$status" = 1 ] || { echo "backtrace ($mode): exit status $status, want 1" >&2; exit 1; }
  # (the work directory is in the program's name: the program name is not compared)
  sed "s|$work/p|PROG|" "$work/err" > "$work/err2"
  diff -u "$dir/want" "$work/out" >&2 || { echo "backtrace ($mode): stdout differs" >&2; exit 1; }
  [ -z "${BT_UPDATE:-}" ] || cp "$work/err2" "$dir/want_err_$mode"
  diff -u "$dir/want_err_$mode" "$work/err2" >&2 || { echo "backtrace ($mode): stderr differs" >&2; exit 1; }
done
echo "backtrace: ok"
