#!/usr/bin/env bash
# scripts/seed-mrustc.rb: what it makes in an empty place is what the first build of a program then takes (docs/notes/mrustc-speed.md,
# "Filled by the setup"); a second run finds it there, a program that does not build is told, and nothing is left behind.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp" 2>/dev/null || { sleep 2; rm -rf "$tmp"; }' EXIT
unset NFCXX_CACHE NFCXX_CACHE_LOG NFCXX_ASM_SHARED NFCXX_RELINK NFCXX_RELINK_SHARED NFCXX_CACHE_WARM MRUSTC_NFCC_KEEP
export NFCXX_MRUSTC_SNAPSHOT_DIR=$tmp/snapshot
fail() { echo "FAIL $*"; exit 1; }
mkdir "$tmp/work" "$tmp/snapshot"
seed() {
  local status=0
  TMPDIR=$tmp/work ruby "$root/scripts/seed-mrustc.rb" || status=$?
  # (a build's directory is removed by a process of its own, which can end after the build)
  local tries=100
  while [ -n "$(ls "$tmp/work")" ] && [ $((tries -= 1)) -gt 0 ]; do sleep 0.1; done
  [ -z "$(ls "$tmp/work")" ] || fail "left behind: $(ls "$tmp/work")"
  return $status
}
out=$(seed) || fail "the first run: $out"
[[ $out == *"are compiled" ]] || fail "$out"
stored=$(find "$tmp/snapshot/asm" -type f | wc -l)
[ "$stored" -ge 1000 ] || fail "only $stored entries"
out=$(seed) || fail "the second run: $out"
[[ $out == *"compiled already" ]] || fail "filled again: $out"

cat >"$tmp/program.rs" <<'EOF'
use std::collections::HashMap;
#[derive(Debug)] struct Word { text: String, count: usize }
fn main() {
  let mut counts: HashMap<String, usize> = HashMap::new();
  for w in "the cat and the dog and the bird".split_whitespace() { *counts.entry(w.to_string()).or_insert(0) += 1; }
  let mut words: Vec<Word> = counts.into_iter().map(|(text, count)| Word { text, count }).collect();
  words.sort_by(|a, b| b.count.cmp(&a.count).then(a.text.cmp(&b.text)));
  for w in &words { println!("{:>5} {}", w.text, w.count); }
  let v: Vec<i32> = (1..6).collect();
  println!("{:?} {}", v, v.iter().sum::<i32>());
}
EOF
build() {   # build CACHE: its log is CACHE.log
  "$root/scripts/mrustc-monomir.sh" --cache="$tmp/$1" --cache-log="$tmp/$1.log" "$tmp/program.rs" -o "$tmp/$1.out" -O
  "$tmp/$1.out" >"$tmp/$1.txt"
}
build seeded
NFCXX_ASM_SHARED= build alone
cmp "$tmp/seeded.txt" "$tmp/alone.txt" || fail "another output"
[ "$(wc -l <"$tmp/seeded.txt")" = 6 ] || fail "$(cat "$tmp/seeded.txt")"
hits=$(sed -n 's/^mrustc-asm hits=\([0-9]*\) .*/\1/p' "$tmp/seeded.log")
[ "$hits" -ge 60 ] || fail "the first build restored $hits"
grep -q '^mrustc-asm hits=0 ' "$tmp/alone.log" || fail "a build with no store restored something"
if [[ $OSTYPE == linux* && $HOSTTYPE == x86_64 ]]; then
  grep -q '^mrustc-relink ok' "$tmp/seeded.log" || fail "$(grep relink "$tmp/seeded.log" || echo "no relink request")"
fi

# a compiler that fails: the status says so, and nothing is marked as filled
if out=$(MRUSTC=/bin/false NFCXX_MRUSTC_SNAPSHOT_DIR=$tmp/none seed 2>&1); then fail "a failure passed: $out"; fi
[ -z "$(find "$tmp/none" -name 'seeded-*' 2>/dev/null)" ] || fail "marked"
echo "seed checks passed: $stored entries, $hits functions of a first build"
