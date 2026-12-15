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
  "$driver" --cache=objects --cache-log=cache.log main.rs -o program "$@"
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
# This file is absent from mrustc's depfile. The frontend must see its edits.
echo 'fn main() { println!("{}", include_str!("text")); }' >main.rs
printf first >text
check miss first
check hit first
printf second >text
check miss second
echo "mrustc cache checks passed"
