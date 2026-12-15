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
check hit one
echo 'fn main() { println!("two"); }' >main.rs
check miss two
check miss two -O
check hit two -O
MRUSTC_MONOMIR_OWN=1 check miss two
# This file is absent from mrustc's depfile. The frontend must see its edits.
echo 'fn main() { println!("{}", include_str!("text")); }' >main.rs
printf first >text
check miss first
check hit first
printf second >text
check miss second
echo "mrustc cache checks passed"
