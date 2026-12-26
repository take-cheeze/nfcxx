#!/usr/bin/env bash
# The store of compiled library functions that all programs share (NFCXX_ASM_SHARED; docs/notes/mrustc-speed.md, "The
# assembly that all programs share"). run-monomir.sh --shared builds every fixture with one; here are its rules.
# Needs scripts/setup-mrustc.sh, the snapshot compiler and the compiled helpers.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
tmp=$(mktemp -d)
# (the base of a cache directory for the next link is made after a build has ended: wait until nothing is at work there)
finish() {
  local status=$?
  cd /
  for _ in $(seq 100); do [ -n "$(find "$tmp"/*.cache/mrustc/base -mindepth 1 -type d 2>/dev/null)" ] || break; sleep 0.1; done
  rm -rf "$tmp" 2>/dev/null || { sleep 2; rm -rf "$tmp"; }
  exit $status
}
trap finish EXIT
cd "$tmp"
driver=$root/scripts/mrustc-monomir.sh
unset NFCXX_CACHE NFCXX_CACHE_LOG MRUSTC_NFCC_KEEP MRUSTC_MONOMIR_OWN NFCXX_NO_ASM_CACHE NFCXX_PATHB_SSA_BUILD_BACKEND
export NFCXX_ASM_SHARED=$tmp/shared
fail() { echo "FAIL $*"; cat cache.log; exit 1; }
. "$root/scripts/nfcxx-mrbbc-fresh.sh"
for helper in pathb-ssa-build monomir-to-pathb; do
  nfcxx_mrbbc_fresh "$root" "$root/build/mrbbc-scripts/$helper" || { echo "run-shared: no fresh $helper; run scripts/setup-mrbbc-scripts.rb --script=$helper"; exit 1; }
done
# source NAME NUMBER: a program of its own, with a type, a closure and a constant that no other has
source_of() {
  cat >"$1.rs" <<EOF
use std::hint::black_box;
#[derive(Debug, Clone, PartialEq)] struct Own$2 { a: u32, name: String }
#[inline(never)] fn own(n: u32) -> u32 { if n < 2 { n + $2 } else { own(n - 1).wrapping_mul(3) ^ own(n - 2) } }
fn main() {
  let mut v: Vec<u32> = (0..black_box(5u32)).map(|x| x * $2).collect();
  v.push(own(black_box(6)));
  v.sort();
  let o = Own$2 { a: v[0], name: format!("{:?}", v) };
  println!("{:?} {:>6.2} {}", o.clone(), f64::from(v[1]) / 3.0, o == o.clone());
}
EOF
}
settle() { for _ in $(seq 200); do [ -d "$1/mrustc/ssa" ] && [ ! -e "$1/mrustc/filling" ] && return; sleep 0.05; done; fail "the entries of $1 were not written"; }
# build NAME CACHE: and the program prints what the one built without a cache does
build() {
  : >cache.log
  "$driver" "$1.rs" -o "$1.ref" -O
  "$driver" --cache="$2" --cache-log=cache.log "$1.rs" -o "$1" -O 2>err.log || { cat err.log; fail "$1 does not build"; }
  [ ! -s err.log ] || { cat err.log; fail "$1: a message"; }
  [ "$("./$1")" = "$("./$1.ref")" ] || fail "$1 prints '$("./$1")'"
  settle "$2"
}
hits() { sed -n 's/^mrustc-asm hits=\([0-9]*\) .*/\1/p' cache.log; }
entries() { find "$1" -type f ! -name ok | wc -l; }

# The helpers that a kept text brings are the SSA step's.
ruby -I"$root/scripts" -e '
  require "pathb-asm-entry"
  { "check" => PathbAsmEntry::CHECK, "fence" => PathbAsmEntry::FENCE }.each do |name, code|
    text = File.read(ARGV[0])[/^ *"#{name}" => (\["\\t\.text".*?\]),$/m, 1] or abort "no #{name} helper in pathb-ssa-build"
    abort "the #{name} helper differs from the one of pathb-ssa-build" unless eval(text).join("\n") == code
  end
' "$root/scripts/pathb-ssa-build"

source_of one 7; source_of two 11
build one one.cache
[ "$(hits)" = 0 ] || fail "an empty store gave $(hits)"
stored=$(entries shared)
[ "$stored" -ge 20 ] || fail "only $stored entries"
# nothing of the program itself is there, but its start (main, the same in all)
own=$(grep -lE 'c[A-Z]3bin' -r shared | wc -l)
[ "$own" -le 1 ] || fail "$own entries name a program's items"
# another program, with a cache directory of its own: its first build takes them, by the compiled step
build two two.cache
[ "$(hits)" -ge 20 ] || fail "the second program restored $(hits)"
! grep -q '^mrustc-asm-emit' cache.log || fail "the Ruby step built it"
# an edit of it restores all but what changed, from the store what its own cache does not have
sed -i.bak 's/n + 11/n + 12/' two.rs
build two two.cache
[ "$(hits)" -gt 25 ] || fail "the edit restored $(hits)"
grep -Eq '^mrustc-asm-emit restored=[1-9]' cache.log || fail "the edit did not append"
# the store is gone: an edit compiles again what was only there
mv shared gone
sed -i.bak 's/n + 12/n + 13/' two.rs
build two two.cache
mv gone kept; rm -rf shared; cp -R kept shared
# a session takes from it and adds to it
source_of three 13
"$driver" three.rs -o three.ref -O
: >cache.log
coproc SESSION { NFCXX_CACHE=$tmp/three.cache NFCXX_CACHE_LOG=$tmp/cache.log "$root/scripts/mrustc-session.rb" three.rs -o three -O; }
for n in 13 14 15; do
  sed -i.bak "s/n + [0-9]*/n + $n/" three.rs
  echo build >&"${SESSION[1]}"
  read -r reply <&"${SESSION[0]}"; [ "$reply" = ok ] || fail "session: $reply"
  "$driver" three.rs -o three.ref -O
  [ "$(./three)" = "$(./three.ref)" ] || fail "session: $(./three)"
  settle three.cache
done
writer=${SESSION[1]}; pid=$SESSION_PID; exec {writer}>&-; wait "$pid"
[ "$(sed -n 's/^mrustc-asm hits=\([0-9]*\) .*/\1/p' cache.log | awk '$1 >= 20' | wc -l)" = 3 ] || fail "session"
# damaged entries are not used
for entry in shared/*/*; do case $entry in */ok) ;; *) printf x >>"$entry" ;; esac; done
build two two2.cache
[ "$(hits)" = 0 ] || fail "damaged entries were restored"
# none, and a place that cannot be written: the build is as before
rm -rf shared
NFCXX_ASM_SHARED= build two two3.cache
[ ! -e shared ] || fail "a store was made"
: >file
NFCXX_ASM_SHARED=$tmp/file/asm build two two4.cache
# the version used last and three more stay (its own name, a digest, may start with a 0 too)
for n in 1 2 3 4 5 6; do d=shared/$(printf '%064d' $n); mkdir -p "$d"; : >"$d/ok"; touch -d "2020-01-0$n" "$d"; done
mkdir -p shared/other
build two two5.cache
[ "$(ls shared | grep -c '^0\{60\}')" = 3 ] && [ -d "shared/$(printf '%064d' 6)" ] && [ -d shared/other ] || { ls shared; fail "the old versions"; }
echo "shared store checks passed: $stored entries of one program"
