#!/usr/bin/env bash
# The world image (docs/notes/mrbbc-world-image.md): a program restored from the world its boot made runs its entry as the
# booted program does.
#   - scripts/mrbbc-world-image.rb takes the image of app.rb in nfcast-rb at its entry (Game#main_loop): the boot's output
#     is the program's, and the run stops when the entry starts;
#   - restored, the program prints what the booted one prints from the entry on (its whole output less the boot's), and
#     returns the same value: in nfcast-rb, and compiled (QBE) in each value layout (8 from nfcast-rb's image; 4 and 16 from
#     the image the compiled program lowered with --world-enter takes, and 8 that way too, which is the same image), also
#     under GC stress (MRBBC_GC_THRESHOLD=1, the restore and the entry collecting at every allocation), and with the image
#     linked into the program (--embed; MRBBC_WORLD_RESTORE=0 runs the boot instead);
#   - the restored run's ARGV is its own command line's;
#   - gems.rb, built without mruby-time and mruby-string-ext, sees the same removed class and methods restored as booted;
#   - an image is refused by a program of another layout, a damaged or truncated image, and one of another program
#     (MRBBC_WORLD_RESTORE_PROGRAM, the IR's digest the image records): each is an error (status 1), nothing runs;
#   - a world an image cannot hold is refused when it is taken (status 3, the reason on stderr, no image): refuse/*.rb, each
#     with its reason in its first line; an entry never called gives no image (status 1); a --sym-ids program is refused;
#   - the startup of heavy.rb (a boot that computes tables) booted and restored, which it prints.
# Exit 77 (skip) without mrbc_rb (Prism; run under bundle exec) or the mruby tool.
set -u
root=$(cd "$(dirname "$0")/../../.." && pwd)
MRBC=${MRBC:-$root/bc2cpp/tools/mrbc_rb/bin/mrbc_rb}
export MRBC_FALLBACK=${MRBC_FALLBACK:-/nonexistent}
QBE=${QBE:-$(ruby "$root/scripts/pathb-cg.rb")}
if [ ! -x "$MRBC" ] || [ ! -x "$QBE" ] || [ ! -x "$root/build/mruby-tool/bin/mruby" ]; then
  echo "mrbbc-world-image: skipped (needs mrbc_rb, a code generator at $QBE and the mruby tool)"
  exit 77
fi
export MRBC
work=$(mktemp -d "${TMPDIR:-/tmp}/mrbbc-world-image.XXXXXX")
trap 'rm -rf "$work"' EXIT
src=$root/tools/mrbbc
rt=$root/tests/mrbbc/runtime
here=$root/tests/mrbbc/world_image
# the lowerer (tests/mrbbc/lower/build_lower.sh: the lowering suite's build, kept for the same sources) and the nfcast-rb
# host (a copy of the build kept in build/nfcast-rb, scripts/nfcast-rb-build.rb --cached), at once
"$root/tests/mrbbc/lower/build_lower.sh" "$work/lower" &
lower_pid=$!
NFCAST_RB_UNHOSTED=1 ruby "$root/scripts/nfcast-rb-build.rb" --cached "$work/nfcast-rb" > /dev/null || exit 1
wait "$lower_pid" || exit 1
X=$work/nfcast-rb
export MRBBC_LOWER=$work/lower NFCAST_RB=$X MRBBC_WORLD_CACHE=$work/cache
unset MRBBC_WORLD_DUMP MRBBC_WORLD_DUMP_AT MRBBC_WORLD_IMAGE MRBBC_WORLD_RESTORE MRBBC_WORLD_RESTORE_PROGRAM \
  MRBBC_WORLD_IMAGE_PROGRAM MRBBC_GC_THRESHOLD NFCAST_RB_TIER NFCAST_RB_SO NFCAST_RB_SO_AFTER
onig_out=$("$rt/naraku.sh") || exit 1
onig_inc=$(printf '%s\n' "$onig_out" | sed -n 1p)
onig_lib=$(printf '%s\n' "$onig_out" | sed -n 2p)
image="$root/scripts/mrbbc-world-image.rb"
fail=0
bad() { echo "FAIL $*"; fail=1; }

# the runtime and the driver of each layout
for v in 8 4 16; do
  cc -std=c99 -O1 -Wall -Wextra -Werror -DMRBBC_VALUE=$v -I"$onig_inc" -c -o "$work/rt$v.o" "$rt/mrbrt.c" || exit 1
  cc -std=c99 -Wall -Wextra -Werror -DMRBBC_VALUE=$v -c -o "$work/driver$v.o" "$rt/driver.c" || exit 1
done
# program IR V OUT [OBJ...]: the IR compiled (QBE) and linked with the runtime of layout V (and the objects OBJ)
program() {
  local ir=$1 v=$2 out=$3
  shift 3
  "$root/scripts/mrb.rb" "$root/scripts/pathb-qbe-emit.rb" "$ir" > "$out.ssa" && "$QBE" "$out.ssa" > "$out.s" &&
    cc -o "$out" "$out.s" "$work/rt$v.o" "$work/driver$v.o" "$@" "$onig_lib" -lm
}
# lowered RB V OUT [FLAGS...]: RB lowered for layout V
lowered() {
  local rb=$1 v=$2 out=$3
  shift 3
  "$MRBC" -o "$out.rite" "$rb" > /dev/null 2>&1 && "$work/lower" --value="$v" --no-closed-consts --no-static-const "$@" "$out.rite" > "$out"
}

# --- app.rb: the image from nfcast-rb at the entry
app=$here/app.rb
boot=$(ruby "$image" "$app" -o "$work/app.img" --entry 'Game#main_loop' --ir "$work/app.ir" --embed "$work/app_img.c" -- one 2>&1) ||
  bad "the image of app.rb: $boot"
[ "$boot" = "booting hello x" ] || bad "the boot's output [$boot] (the run stops when the entry starts)"
cd "$here" || exit 1
want=$(NFCAST_RB_TIER=off NFCAST_RB_PRINT_VALUE=1 "$X" "$work/app.ir" one); ws=$?
[ "$ws" = 0 ] && [ "${want%%$'\n'*}" = "booting hello x" ] || bad "the booted run ($ws): [$want]"
entry_on=${want#*$'\n'}
got=$(MRBBC_WORLD_RESTORE=$work/app.img NFCAST_RB_TIER=off NFCAST_RB_PRINT_VALUE=1 "$X" "$work/app.ir" one); gs=$?
[ "$got" = "$entry_on" ] && [ $gs = 0 ] || bad "nfcast-rb restored ($gs): [$got], booted from the entry on: [$entry_on]"

# the digest of the IR, which the image records
digest=$(ruby -rdigest -e 'print Digest::SHA256.file(ARGV[0]).hexdigest' "$work/app.ir")

# compiled, layout 8, from nfcast-rb's image: the environment's image, under GC stress, and the image linked in
program "$work/app.ir" 8 "$work/app8" || exit 1
cc -std=c99 -Wall -Wextra -Werror -c -o "$work/app_img.o" "$work/app_img.c" || exit 1
program "$work/app.ir" 8 "$work/app8e" "$work/app_img.o" || exit 1
b8=$("$work/app8" one)
[ "$b8" = "$want" ] || bad "the compiled program's booted run [$b8], nfcast-rb's [$want]"
got=$(MRBBC_WORLD_RESTORE=$work/app.img "$work/app8" one)
[ "$got" = "$entry_on" ] || bad "compiled (8) restored: [$got]"
got=$(MRBBC_GC_THRESHOLD=1 MRBBC_WORLD_RESTORE=$work/app.img "$work/app8" one)
[ "$got" = "$entry_on" ] || bad "compiled (8) restored under GC stress: [$got]"
got=$("$work/app8e" one)
[ "$got" = "$entry_on" ] || bad "the image linked into the program: [$got]"
got=$(MRBBC_WORLD_RESTORE=0 "$work/app8e" one)
[ "$got" = "$want" ] || bad "MRBBC_WORLD_RESTORE=0 with a linked image runs the boot: [$got]"
# its ARGV is the restored run's own
got=$(MRBBC_WORLD_RESTORE=$work/app.img "$work/app8" two three | grep '^argv')
[ "$got" = 'argv ["two", "three"] boot ["one"]' ] || bad "the restored run's ARGV (and the boot's): [$got]"

# each layout: the image the compiled program lowered with --world-enter takes, restored into the program lowered without it
for v in 8 4 16; do
  lowered "$app" $v "$work/t$v.ir" --world-enter --no-symtab && lowered "$app" $v "$work/p$v.ir" --no-symtab || { bad "lowering for $v"; continue; }
  program "$work/t$v.ir" $v "$work/take$v" && program "$work/p$v.ir" $v "$work/prog$v" || { bad "the programs of $v"; continue; }
  full=$("$work/prog$v" one)
  # (the image records the digest nfcast-rb's image does, so that the two images of layout 8 can be compared)
  b=$(MRBBC_WORLD_IMAGE_PROGRAM=$digest MRBBC_WORLD_IMAGE=$work/img$v MRBBC_WORLD_DUMP_AT='Game#main_loop' "$work/take$v" one)
  bs=$?
  [ $bs = 0 ] && [ "$b" = "booting hello x" ] || { bad "the image of layout $v ($bs): [$b]"; continue; }
  got=$(MRBBC_WORLD_RESTORE=$work/img$v "$work/prog$v" one)
  [ "$b"$'\n'"$got" = "$full" ] || bad "layout $v restored: [$got], booted: [$full]"
  got=$(MRBBC_GC_THRESHOLD=1 MRBBC_WORLD_RESTORE=$work/img$v "$work/prog$v" one)
  [ "$b"$'\n'"$got" = "$full" ] || bad "layout $v restored under GC stress: [$got]"
done
# the interpreter and the compiled program took the same world
cmp -s "$work/img8" "$work/app.img" || bad "the compiled program's image of layout 8 is not nfcast-rb's"

# images a program refuses: another layout, damaged, truncated, another program
err() { # err IMAGE WANT [ENV...]: the restore fails with WANT in its message, status 1, and prints nothing on stdout
  local img=$1 w=$2 out
  shift 2
  out=$(env "$@" MRBBC_WORLD_RESTORE="$img" "$work/app8" one 2> "$work/err.txt"); s=$?
  [ $s = 1 ] && [ -z "$out" ] && grep -q "$w" "$work/err.txt" || bad "restore of $img ($*): status $s [$out] $(cat "$work/err.txt")"
}
err "$work/img4" "another value layout"
printf 'not an image at all' > "$work/junk.img"
err "$work/junk.img" "not a world image"
head -c 200 "$work/app.img" > "$work/short.img"
err "$work/short.img" "cannot be restored"
err "$work/app.img" "another program" MRBBC_WORLD_RESTORE_PROGRAM=0000
got=$(MRBBC_WORLD_RESTORE_PROGRAM=$digest MRBBC_WORLD_RESTORE=$work/app.img "$work/app8" one)
[ "$got" = "$entry_on" ] || bad "the restore with the program's own digest: [$got]"

# --- gems.rb: a build without mruby-time and mruby-string-ext; restored, the gem tables (mrbbc_gem_tables) are the boot's
gems=$here/gems.rb
boot=$(ruby "$image" "$gems" -o "$work/gems.img" --entry 'Probe#main_loop' --ir "$work/gems.ir" --without-gem=time \
  --without-gem=string-ext 2>&1) || bad "the image of gems.rb: $boot"
gwant=$(NFCAST_RB_TIER=off "$X" "$work/gems.ir")
[ "$gwant" = $'booting\nNameError uninitialized constant Time\nfalse\nNoMethodError swapcase' ] ||
  bad "gems.rb booted: [$gwant]"
got=$(MRBBC_WORLD_RESTORE=$work/gems.img NFCAST_RB_TIER=off "$X" "$work/gems.ir")
[ "booting"$'\n'"$got" = "$gwant" ] || bad "gems.rb restored in nfcast-rb: [$got]"
program "$work/gems.ir" 8 "$work/gems8" || exit 1
gb8=$("$work/gems8")  # (the compiled program also prints its value)
[ "${gb8%$'\n'*}" = "$gwant" ] || bad "gems.rb booted compiled (8): [$gb8]"
got=$(MRBBC_GC_THRESHOLD=1 MRBBC_WORLD_RESTORE=$work/gems.img "$work/gems8")
[ "booting"$'\n'"$got" = "$gb8" ] || bad "gems.rb restored compiled (8, GC stress): [$got]"

# worlds an image cannot hold: refused when the image is taken
for rb in "$here"/refuse/*.rb; do
  name=$(basename "$rb" .rb)
  reason=$(sed -n '1s/^# refused: //p' "$rb")
  out=$(ruby "$image" "$rb" -o "$work/r_$name.img" --entry 'G#run' 2>&1); s=$?
  [ $s = 3 ] && [ ! -f "$work/r_$name.img" ] && printf '%s' "$out" | grep -q "refused: .*$reason" ||
    bad "refuse/$name: status $s, [$out]"
done
out=$(ruby "$image" "$app" -o "$work/never.img" --entry 'Game#nothing' 2>&1); s=$?
[ $s = 1 ] && [ ! -f "$work/never.img" ] && printf '%s' "$out" | grep -q "never called" || bad "an entry never called: $s [$out]"
lowered "$app" 8 "$work/sym.ir" --sym-ids || bad "--sym-ids lowering"
out=$(MRBBC_WORLD_IMAGE=$work/sym.img MRBBC_WORLD_DUMP_AT='Game#main_loop' NFCAST_RB_TIER=off "$X" "$work/sym.ir" 2>&1); s=$?
[ $s = 3 ] && printf '%s' "$out" | grep -q "sym-ids" || bad "a --sym-ids program: $s [$out]"

# the startup: heavy.rb booted and restored (compiled, layout 8)
heavy=$here/heavy.rb
ruby "$image" "$heavy" -o "$work/heavy.img" --entry 'App#run' --ir "$work/heavy.ir" > /dev/null || bad "the image of heavy.rb"
if program "$work/heavy.ir" 8 "$work/heavy"; then
  hb=$("$work/heavy"); hr=$(MRBBC_WORLD_RESTORE=$work/heavy.img "$work/heavy")
  [ "$hb" = "$hr" ] || bad "heavy.rb restored [$hr], booted [$hb]"
  t0=$(date +%s%N); for _ in 1 2 3 4 5; do "$work/heavy" > /dev/null; done; t1=$(date +%s%N)
  for _ in 1 2 3 4 5; do MRBBC_WORLD_RESTORE=$work/heavy.img "$work/heavy" > /dev/null; done; t2=$(date +%s%N)
  echo "mrbbc-world-image: heavy.rb booted $(((t1 - t0) / 5000000)) ms, restored $(((t2 - t1) / 5000000)) ms" \
    "(an image of $(wc -c < "$work/heavy.img") bytes)"
fi

if [ $fail = 0 ]; then echo "mrbbc-world-image: ok"; fi
exit $fail
