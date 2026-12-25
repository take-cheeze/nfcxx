#!/usr/bin/env bash
# Source positions (mrbbc_lower --source-positions with a runtime built with MRBBC_SOURCE_POSITIONS=1): a three-file program
# compiled with its debug information (mrbc -g) asks caller and caller_locations where it is, in methods, a block and a
# rescue clause, and reads an exception's backtrace; the output is compared with want (CRuby's positions without its
# labels, and without the frames of builtin methods, which keep none). A program and a runtime that disagree on the flag
# must fail to link. The C backend: QBE is not needed.
#
#   tests/mrbbc/source_positions/run.sh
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
# relative names, as the program is compiled from its own directory
(cd "$dir" && "$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb" -g -o "$work/p.rite" a.rb c.rb b.rb)
want=$(cat "$dir/want")
# (--gc-split: a frame record without the words that few frames use)
for split in 1 0; do
  sf= lf=
  [ $split = 1 ] && sf=-DMRBBC_GC_SPLIT=1 lf=--gc-split
  "$work/lower" --source-positions $lf "$work/p.rite" > "$work/p.ir"
  ruby "$root/scripts/pathb-c-emit.rb" "$work/p.ir" > "$work/p.c"
  $cc -std=gnu99 -O1 -w $flags $sf -I"$rt" -I"$onig_inc" -c "$rt/mrbrt.c" -o "$work/rt.o"
  $cc -std=gnu99 -O1 -w $flags $sf -I"$rt" -c "$rt/driver.c" -o "$work/drv.o"
  $cc -std=c99 -O1 -w $flags $sf -I"$rt" -c "$work/p.c" -o "$work/p.o"
  $cc -o "$work/p" "$work/p.o" "$work/rt.o" "$work/drv.o" "$onig_lib" -lm
  got=$("$work/p")
  if [ "$got" != "$want" ]; then
    printf 'source positions (split %s): got\n%s\nwant\n%s\n' "$split" "$got" "$want" >&2
    exit 1
  fi
  [ $split = 1 ] && for f in p rt drv; do cp "$work/$f.o" "$work/${f}_split.o"; done
done
# a runtime and lowered code that disagree on a flag (frame records of different sizes) must not link
"$work/lower" "$work/p.rite" > "$work/off.ir"
ruby "$root/scripts/pathb-c-emit.rb" "$work/off.ir" > "$work/off.c"
$cc -std=c99 -O1 -w -DMRBBC_VALUE=8 -I"$rt" -c "$work/off.c" -o "$work/off.o"
$cc -std=gnu99 -O1 -w -DMRBBC_VALUE=8 -I"$rt" -I"$onig_inc" -c "$rt/mrbrt.c" -o "$work/rt_off.o"
$cc -std=gnu99 -O1 -w -DMRBBC_VALUE=8 -I"$rt" -c "$rt/driver.c" -o "$work/drv_off.o"
$cc -o "$work/off" "$work/off.o" "$work/rt_off.o" "$work/drv_off.o" "$onig_lib" -lm # the matching pair links
for pair in "off.o rt.o drv.o" "p.o rt_off.o drv_off.o" "p_split.o rt.o drv.o" "p.o rt_split.o drv_split.o"; do
  set -- $pair
  if $cc -o "$work/mixed" "$work/$1" "$work/$2" "$work/$3" "$onig_lib" -lm 2> "$work/mixed.log"; then
    echo "source positions: $1 linked with $2" >&2
    exit 1
  fi
  grep -q mrbbc_main_object "$work/mixed.log" || { cat "$work/mixed.log" >&2; exit 1; }
done
echo "source positions: ok"
