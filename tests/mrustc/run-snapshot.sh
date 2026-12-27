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
fail() {
  [ ! -f "$tmp/log" ] || cat "$tmp/log"
  # (why an image was not written or not used: the compiler's message, the files, the room for them)
  [ ! -f "$tmp/snap.stderr" ] || grep -a '^mrustc-snapshot' "$tmp/snap.stderr" || true
  ls -li --full-time "$tmp"/images*/*.image* 2>/dev/null | grep -v '\.inst' || true
  df -m "$tmp" | tail -n 1
  echo "FAIL $1"
  exit 1
}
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

# Each source has its own: a program finds its instances again after another one was built in between. A new source starts
# from what the last build left, the number of files has a limit, and no temporary name stays.
cached() {
  MRUSTC_INSTANCE_STATS=1 compile mrustc-snapshot "$std" "$tmp/snap" "$@" || return 1
  sed -n 's/^mrustc-instances .* cached=\([0-9]*\) .*/\1/p' "$tmp/snap.stderr"
}
before=$(cached "$root/tests/mrustc/speed.rs" -O)
other=$(cached "$root/tests/mrustc/bench/hash.rs" -O)
again=$(cached "$root/tests/mrustc/bench/hash.rs" -O)
after=$(cached "$root/tests/mrustc/speed.rs" -O)
[ "${before:-0}" -gt 0 ] && [ "$after" = "$before" ] || fail "instances after another program: $after, before it $before"
[ "${other:-0}" -gt 0 ] && [ "$again" -gt "$other" ] || fail "a new source's instances: $other, then $again"
image=$(ls "$tmp/images" | grep "\.image$")
for i in $(seq 70); do echo x >"$tmp/images/$image.0.$i.inst"; touch -d "2020-01-01 00:00:$((i % 60))" "$tmp/images/$image.0.$i.inst"; done
cp "$root/tests/mrustc/hello.rs" once.rs
compile mrustc-snapshot "$std" "$tmp/snap" once.rs
[ "$(ls "$tmp/images" | grep -c "\.inst$")" -le 65 ] || fail "the number of instance caches"
[ -z "$(ls "$tmp/images" | grep "\.tmp" || true)" ] || fail "a temporary file beside the image"
[ "$(cached "$root/tests/mrustc/speed.rs" -O)" = "$before" ] || fail "the newer instance caches stay"
ok "instances of each source"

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

# A caller's descriptor gets a line once the files are complete, and none when the program has an error.
NFCXX_MRUSTC_DONE_FD=9 compile mrustc-snapshot "$std" "$tmp/snap" "$src" 9>"$tmp/done" || fail "done: exit $?"
[ "$(cat "$tmp/done")" = 0 ] && cmp -s "$tmp/ref.mir" "$tmp/snap.mir" || fail "done: '$(cat "$tmp/done")'"
echo 'fn main() { undefined(); }' >"$tmp/error.rs"
! NFCXX_MRUSTC_DONE_FD=9 compile mrustc-snapshot "$std" "$tmp/bad" "$tmp/error.rs" 9>"$tmp/done" || fail "done: no error"
[ ! -s "$tmp/done" ] || fail "done after an error: '$(cat "$tmp/done")'"
ok "end of the files"

# Other switches and other command lines compile the ordinary way.
NFCXX_MRUSTC_SNAPSHOT=0 same "switched off" direct "$src"
compile mrustc-snapshot "$std" "$tmp/snap" "$src" --crate-type rlib --crate-name hello_lib || fail "library crate"
[ "$(how)" = direct ] || fail "library crate: $(how)"
ok "library crate"

# A changed library file ends the image's use. The copy has the same content and time, and another inode.
mkdir libs
# (without the store beside the libraries, where suites that run at the same time write and remove files)
for file in "$std"/*; do
  [ "$file" = "$std/nfcxx-snapshot" ] || cp -as "$file" libs/
done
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

# The state that is saved has halves of old stack addresses in it (0x7ffc00000000, and 0x7ffc3f800000 with a float below).
# A process whose stack is beside one of them takes it for an address of its own and must not write the image: another one does.
"${CC:-cc}" -O1 -o stack-at "$root/tests/mrustc/stack-at.c"
compile mrustc "$std" "$tmp/ref" "$src"
for low in 0 3f800000; do
  export NFCXX_MRUSTC_SNAPSHOT_DIR=$tmp/images-$low
  ./stack-at $low "$bin/mrustc-snapshot" "$src" -o "$tmp/snap" -L "$std" --edition 2021 -C codegen-type=monomir >/dev/null 2>snap.stderr ||
    fail "stack at $low: exit $?"
  [ "$(how)" = prepared ] && cmp -s "$tmp/ref.mir" "$tmp/snap.mir" || fail "stack at $low: $(how)"
  # (if the first process is never refused any more, this case has nothing to show)
  grep -q 'the prepared state refers to this process' snap.stderr || fail "stack at $low: not refused"
  # (here, where what the second process said is still in the file)
  ls "$NFCXX_MRUSTC_SNAPSHOT_DIR"/*.image >/dev/null 2>&1 || fail "stack at $low: the second process wrote no image"
  same "an image after a stack at $low" restored "$src"
done

# The driver uses the snapshot compiler by default, and the program runs.
unset NFCXX_MRUSTC_SNAPSHOT_DIR
export NFCXX_MRUSTC_SNAPSHOT_DIR=$tmp/images
"$root/scripts/mrustc-monomir.sh" "$src" -o "$tmp/hello" >"$tmp/driver.log" 2>&1 || { cat "$tmp/driver.log"; fail "driver"; }
[ "$(how)" != direct ] || fail "driver: direct"
[ "$("$tmp/hello")" = "Hello, world!" ] || fail "driver: output"
ok "driver"
echo "pass $pass"
