#!/usr/bin/env bash
# Integration checks using a real mrustc, QBE and linker.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
driver=$root/scripts/mrustc-monomir.sh
unset NFCXX_CACHE NFCXX_CACHE_LOG MRUSTC_NFCC_KEEP MRUSTC_MONOMIR_OWN
check() {
  local status=$1 expected=$2
  shift 2
  : >cache.log
  NFCXX_PATHB_SSA_BUILD_BACKEND=ruby "$driver" --cache=objects --cache-log=cache.log main.rs -o program "$@"
  grep -q "^mrustc $status " cache.log || { cat cache.log; exit 1; }
  [[ $(./program) == "$expected" ]]
  rm program
}
echo 'fn main() { println!("one"); }' >main.rs
check miss one
grep -Eq '^mrustc-ssa hits=0 misses=[1-9]' cache.log
check hit one
! grep -q '^mrustc-ssa ' cache.log || exit 1
# A comment changes the source key without changing the emitted MIR.
echo '// edited' >>main.rs
check miss one
grep -q '^mrustc-mir hit ' cache.log
! grep -q '^mrustc-ssa ' cache.log || exit 1
check hit one
echo 'fn main() { println!("two"); }' >main.rs
check miss two
# An edit to a literal can change only the data section.
grep -Eq '^mrustc-ssa hits=[1-9]' cache.log
check miss two -O
! grep -q "^mrustc-mir hit " cache.log || exit 1
check hit two -O
MRUSTC_MONOMIR_OWN=1 check miss two
! grep -q "^mrustc-mir hit " cache.log || exit 1
# Change executable IR while retaining an unchanged caller and helper.
for n in 3 7; do
  cat >main.rs <<EOF
#[inline(never)] fn unchanged(x: i32) -> i32 { x * 2 }
#[inline(never)] fn changed(x: i32) -> i32 { x + $n }
fn main() { println!("{}", changed(unchanged(5))); }
EOF
  check miss "$((10+n))"
  grep -Eq '^mrustc-ssa hits=[1-9][0-9]* misses=[1-9]' cache.log
done
grep -Eq '^mrustc-lowered hits=[1-9][0-9]* misses=[1-9]' cache.log
# A corrupt lowered function must be translated again on the next edit.
for entry in objects/mrustc/lowered/*/*; do printf truncated >"$entry"; done
sed -i.bak 's/x + 7/x + 8/' main.rs
check miss 18
grep -Eq '^mrustc-lowered hits=0 misses=[1-9]' cache.log
# This file is absent from mrustc's depfile. The frontend must see its edits.
echo 'fn main() { println!("{}", include_str!("text")); }' >main.rs
printf first >text
check miss first
! grep -q "^mrustc-lowered " cache.log || exit 1
check hit first
printf second >text
check miss second
# A linker failure must reach the caller even if the concurrent cache
# writer succeeds. The same link inputs can be reused on the retry.
mkdir fake-bin
printf '%s\n' '#!/bin/sh' 'exit 71' >fake-bin/cc
chmod +x fake-bin/cc
echo 'fn main() { println!("retry"); }' >main.rs
status=0
PATH="$PWD/fake-bin:$PATH" "$driver" --cache=objects main.rs -o program || status=$?
[[ $status == 71 ]]
check hit retry
# A cached caller keeps a static callee live. Changing just the root
# makes both dead, even when the cache still contains their SSA.
cat >sample.ir <<'IR'
(ir-module "sample" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4) (double 8) (long_double 16)))
(function "helper" (ret void) (params) (static) (return))
(function "caller"
  (ret void)
  (params)
  (static)
  (eval (call void &"helper"))
  (return)
)
(function "main" (ret int) (params) (eval (call void &"caller")) (return (const int 0)))
IR
compare_asm() {
  ruby "$root/scripts/pathb-ssa-build" -o expected.s sample.ir
  NFCXX_CACHE="$tmp/asm" NFCXX_CACHE_LOG="$tmp/asm.log" ruby -r"$root/scripts/pathb-function-cache.rb" \
    "$root/scripts/pathb-ssa-build" -o actual.s sample.ir
  cmp expected.s actual.s
}
compare_asm
compare_asm
grep -q '^mrustc-ssa hits=3 misses=0' asm.log
sed -i.bak 's/ (eval (call void \&"caller"))//' sample.ir
compare_asm
grep -q '^mrustc-ssa hits=0 misses=1' asm.log
# A truncated cache entry falls back to the original body.
for entry in asm/mrustc/ssa/*/*; do printf truncated >"$entry"; done
compare_asm
# Even a checksum-valid entry must decode to the expected pair of forms.
ruby -rdigest -e 'ARGV.each { |path| File.write(path, Digest::SHA256.hexdigest("[") + "\n[") }' asm/mrustc/ssa/*/*
compare_asm
grep -q '^mrustc-ssa hits=0 misses=1' asm.log
# Keep the function identical while changing how it addresses a global.
if [[ $OSTYPE == linux* && $HOSTTYPE == x86_64 ]]; then
  cat >sample.ir <<'IR'
(ir-module "linkage" (layout (short 2) (int 4) (long 8) (long_long 8) (pointer 8) (float 4) (double 8) (long_double 16)))
(global "counter" int 4 4 (init (zero 0 4)))
(function "get" (ret int) (params) (let %0 int (load int @"counter")) (return %0))
IR
  compare_asm
  compare_asm
  grep -q '^mrustc-emission hits=1 misses=0' asm.log
  cp actual.s ordinary.s
  sed -i.bak 's/4 4 (init/4 4 (thread) (init/' sample.ir
  : >asm.log
  compare_asm
  grep -q '^mrustc-ssa hits=1 misses=0' asm.log
  grep -q '^mrustc-emission hits=0 misses=1' asm.log
  ! cmp -s actual.s ordinary.s || exit 1
  for entry in asm/mrustc/emission/*/*; do printf truncated >"$entry"; done
  compare_asm
fi
# The compiled SSA helper has no cache hooks. A cold build that used it fills the function
# cache afterwards, so that the next edit reuses the unchanged functions.
. "$root/scripts/nfcxx-mrbbc-fresh.sh"
if nfcxx_mrbbc_fresh "$root" "$root/build/mrbbc-scripts/pathb-ssa-build"; then
  cat >main.rs <<EOF
#[inline(never)] fn unchanged(x: i32) -> i32 { x * 2 }
#[inline(never)] fn changed(x: i32) -> i32 { x + 1 }
fn main() { println!("{}", changed(unchanged(5))); }
EOF
  "$driver" --cache=warm main.rs -o program
  [[ $(./program) == 11 ]]
  for _ in $(seq 100); do
    [ -n "$(ls warm/mrustc/ssa/* 2>/dev/null)" ] && break
    sleep 0.1
  done
  sleep 1
  sed -i.bak 's/x + 1/x + 2/' main.rs
  : >cache.log
  "$driver" --cache=warm --cache-log=cache.log main.rs -o program
  [[ $(./program) == 12 ]]
  grep -Eq '^mrustc-ssa hits=[1-9]' cache.log || { cat cache.log; exit 1; }
fi
# The digests of the input files are kept with each file's identity (objects/mrustc/file-digests). A tool whose
# bytes change is hashed again, even with its size and modification time as they were, and the build is a miss;
# a build without the record gives the same key.
echo 'fn main() { println!("digests"); }' >main.rs
cp "${NFCXX_QBE:-$root/build/qbe/qbe}" qbe-copy
touch -d '2020-01-01 00:00:00' qbe-copy
export NFCXX_QBE=$tmp/qbe-copy
sleep 2.1  # the record skips a file changed in the last two seconds
check miss digests
check hit digests
[ -s objects/mrustc/file-digests ] || { echo "no file-digests record"; exit 1; }
ruby -e 'exit Marshal.load(File.binread(ARGV[0])).key?(ARGV[1]) ? 0 : 1' objects/mrustc/file-digests "$tmp/qbe-copy" ||
  { echo "the tool is not in the file-digests record"; exit 1; }
NFCXX_CACHE_NO_FILE_DIGESTS=1 check hit digests
ruby -e 'File.open(ARGV[0], "r+b") { |f| f.seek(-1, IO::SEEK_END); b = f.getbyte; f.seek(-1, IO::SEEK_END); f.putc(b ^ 1) }' qbe-copy
touch -d '2020-01-01 00:00:00' qbe-copy
check miss digests
check hit digests
: >objects/mrustc/file-digests  # a damaged record is ignored and written again
check hit digests
unset NFCXX_QBE
echo "mrustc cache checks passed"
