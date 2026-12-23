#!/usr/bin/env bash
# The snapshot compiler (scripts/mrustc-snapshot.cpp, bin/mrustc-snapshot) writes the MIR the ordinary
# mrustc writes, whether it loads the standard library itself or starts from a saved image, and it
# stops using an image when the library or the image file changes.
# Needs scripts/setup-mrustc.sh (Linux x86-64). See docs/notes/mrustc-monomir.md.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
bin=${MRUSTC_BIN:-$root/build/mrustc/src/bin}
std=${MRUSTC_STD:-$root/build/mrustc/src/output-1.90.0}
if [ ! -x "$bin/mrustc-snapshot" ]; then
  echo "run-snapshot: no mrustc-snapshot (scripts/setup-mrustc-session.sh builds it on Linux x86-64), skipped"
  exit 0
fi
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
unset MRUSTC MRUSTC_NFCC_KEEP MRUSTC_MONOMIR_OWN NFCXX_MRUSTC_SNAPSHOT NFCXX_CACHE
export MRUSTC_TARGET_VER=1.90
# Wait for each image to be written, so that the next compile finds it.
export NFCXX_MRUSTC_SNAPSHOT_DIR=$tmp/images NFCXX_MRUSTC_SNAPSHOT_LOG=$tmp/log NFCXX_MRUSTC_SNAPSHOT_WAIT=1

pass=0
fail() { echo "FAIL $1"; [ ! -f "$tmp/log" ] || cat "$tmp/log"; exit 1; }
ok() { echo "ok   $1"; pass=$((pass + 1)); }

# compile COMPILER DIR OUT SOURCE [flags]: the frontend command of scripts/mrustc-monomir.sh
compile() {
  local compiler=$1 dir=$2 out=$3 src=$4
  shift 4
  "$bin/$compiler" "$src" -o "$out" -L "$dir" --edition 2021 -C codegen-type=monomir "$@" >"$out.stdout" 2>"$out.stderr"
}
# how NAME: what the last compile did (prepared, restored or direct)
how() { tail -n 1 "$tmp/log" | cut -d' ' -f2; }
# same NAME STATE SOURCE [flags]: the snapshot compiler does STATE and writes the reference MIR
same() {
  local name=$1 state=$2
  shift 2
  compile mrustc-snapshot "$std" "$tmp/snap" "$@" || fail "$name: exit $?"
  [ "$(how)" = "$state" ] || fail "$name: $(how), expected $state"
  cmp -s "$tmp/ref.mir" "$tmp/snap.mir" || fail "$name: MIR differs"
  ok "$name"
}

for case in "hello" "hashing" "speed -O" "nested_drop -O"; do
  set -- $case
  src=$root/tests/mrustc/$1.rs
  shift
  compile mrustc "$std" "$tmp/ref" "$src" "$@"
  # The first compile of the suite loads the libraries and saves the image.
  [ -d "$tmp/images" ] && first=restored || first=prepared
  same "$case ($first)" "$first" "$src" "$@"
  same "$case (again)" restored "$src" "$@"
done
[ "$(ls "$tmp/images" | grep -c "\.image$")" = 1 ] || fail "one image for one configuration"
# (beside it, the instance cache of each set of options the image was used with)
ls "$tmp/images" | grep -q "\.inst$" || fail "an instance cache beside the image"

# A crate named on the command line could replace one of the library graph, so only core is bound ahead.
# That is another image.
getopts=$(ls "$std"/libgetopts-*.rlib | head -n 1)
cat >extern.rs <<'EOF'
use getopts::Options;
fn main() { let o = Options::new(); println!("{}", o.short_usage("prog")); }
EOF
compile mrustc "$std" "$tmp/ref" extern.rs --extern "getopts=$getopts"
same "extern crate (prepared)" prepared extern.rs --extern "getopts=$getopts"
same "extern crate (restored)" restored extern.rs --extern "getopts=$getopts"
[ "$(ls "$tmp/images" | grep -c "\.image$")" = 2 ] || fail "a second image for --extern"

# Diagnostics and the exit status of a rejected program are the ordinary compiler's.
echo 'fn main() { let x: u32 = "a"; println!("{}", x) }' >bad.rs
ref_status=0; compile mrustc "$std" "$tmp/ref" bad.rs 2>/dev/null || ref_status=$?
status=0; compile mrustc-snapshot "$std" "$tmp/snap" bad.rs 2>/dev/null || status=$?
[ "$ref_status" != 0 ] && [ "$status" = "$ref_status" ] || fail "type error: exit $status, expected $ref_status"
[ "$(how)" = restored ] || fail "type error: $(how)"
cmp -s "$tmp/ref.stderr" "$tmp/snap.stderr" || fail "type error: diagnostics differ"
ok "type error"

src=$root/tests/mrustc/hello.rs
compile mrustc "$std" "$tmp/ref" "$src"
# A damaged image is not used, and is replaced.
image=$(ls -S "$tmp/images"/*.image | head -n 1)
size=$(stat -c %s "$image")
truncate -s $((size / 2)) "$image"
same "truncated image" prepared "$src"
[ "$(stat -c %s "$image")" = "$size" ] || fail "truncated image was not replaced"
same "replaced image" restored "$src"
printf 'not an image' >"$image"
same "foreign file" prepared "$src"

# Other switches and other command lines compile the ordinary way.
NFCXX_MRUSTC_SNAPSHOT=0 same "switched off" direct "$src"
compile mrustc-snapshot "$std" "$tmp/snap" "$src" --crate-type rlib --crate-name hello_lib || fail "library crate"
[ "$(how)" = direct ] || fail "library crate: $(how)"
ok "library crate"

# A changed library file ends the image's use. The copy has the same content and time, and another inode.
mkdir libs
cp -as "$std"/. libs/
compile mrustc "$tmp/libs" "$tmp/ref" "$src"
export NFCXX_MRUSTC_SNAPSHOT_DIR=$tmp/images2
compile mrustc-snapshot "$tmp/libs" "$tmp/snap" "$src" && [ "$(how)" = prepared ] || fail "linked libraries"
compile mrustc-snapshot "$tmp/libs" "$tmp/snap" "$src" && [ "$(how)" = restored ] || fail "linked libraries: $(how)"
rm libs/liballoc.rlib.hir
cp -p "$std/liballoc.rlib.hir" libs/liballoc.rlib.hir
compile mrustc-snapshot "$tmp/libs" "$tmp/snap" "$src" && [ "$(how)" = prepared ] || fail "changed library: $(how)"
cmp -s "$tmp/ref.mir" "$tmp/snap.mir" || fail "changed library: MIR differs"
compile mrustc-snapshot "$tmp/libs" "$tmp/snap" "$src" && [ "$(how)" = restored ] || fail "changed library, again: $(how)"
ok "changed library"

# The driver uses the snapshot compiler by default, and the program runs.
unset NFCXX_MRUSTC_SNAPSHOT_DIR
export NFCXX_MRUSTC_SNAPSHOT_DIR=$tmp/images
"$root/scripts/mrustc-monomir.sh" "$src" -o "$tmp/hello" >"$tmp/driver.log" 2>&1 || { cat "$tmp/driver.log"; fail "driver"; }
[ "$(how)" != direct ] || fail "driver: direct"
[ "$("$tmp/hello")" = "Hello, world!" ] || fail "driver: output"
ok "driver"
echo "pass $pass"
