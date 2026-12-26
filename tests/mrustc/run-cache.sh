#!/usr/bin/env bash
# Integration checks using a real mrustc, QBE and linker.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
driver=$root/scripts/mrustc-monomir.sh
unset NFCXX_CACHE NFCXX_CACHE_LOG MRUSTC_NFCC_KEEP MRUSTC_MONOMIR_OWN
# The first checks are of the translator's and the SSA step's own function caches: with the assembly cache on, an
# unchanged function reaches neither (it has its own checks below).
export NFCXX_ASM_SHARED=   # (what other programs left is run-shared.sh's)
export NFCXX_NO_ASM_CACHE=1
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
cp "${NFCXX_QBE:-$(ruby "$root/scripts/pathb-cg.rb")}" qbe-copy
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
unset NFCXX_NO_ASM_CACHE
# The assembly cache: a function whose MIR, and that of everything it calls, is as it was is not lowered again, and its
# kept assembly is appended. Each build's output is the program's, whatever was restored.
asm_source() {
  cat >main.rs <<EOF
use std::hint::black_box;
#[inline(never)] fn leaf(x: u32, n: u32) -> u32 { let mut a = x; for i in 0..n { a = a.wrapping_mul(3).wrapping_add(i + $1); } a }
#[inline(never)] fn caller(x: u32, n: u32) -> u32 { let mut s = 0u32; for i in 0..n { s = s.wrapping_add(leaf(x + i, 4)); } s }
#[inline(never)] fn other(x: u32, n: u32) -> u32 { let mut a = x; for i in 0..n { a = (a ^ $2).rotate_left(i % 7); } a }
#[inline(never)] fn text(n: u32) -> String { let mut s = String::new(); for i in 0..n { s.push_str(&format!("{}$3", i)); } s }
static TABLE: [u32; 3] = [1, $4, 3];
#[inline(never)] fn table(n: usize) -> u32 { let mut s = 0; for i in 0..n { s += TABLE[i % 3]; } s }
#[inline(never)] fn half(x: f64, n: u32) -> f64 { let mut a = x; for _ in 0..n { a = a * 0.5 + 0.25; } a }
#[inline(never)] fn fib(n: u32) -> u32 { if n < 2 { n } else { fib(n - 1).wrapping_add(fib(n - 2)) } }
fn main() {
    println!("{} {} {} {} {} {}", caller(black_box(1), black_box(5)), other(black_box(2), black_box(9)),
             text(black_box(3)), table(black_box(7)), half(black_box(3.0), black_box(4)), fib(black_box(15)));
}
EOF
}
asm_hits() { sed -n 's/^mrustc-asm hits=\([0-9]*\) .*/\1/p' cache.log; }
# (the expected output is that of a build with no cache)
asm_check() {
  "$driver" main.rs -o reference
  check miss "$(./reference)"
}
asm_source 1 5 lit 2
asm_check
grep -Eq '^mrustc-asm-emit restored=0 stored=[1-9]' cache.log || { cat cache.log; exit 1; }
# an edit of one function: the others come from their entries (text's literals, table's static and half's constants
# with them)
asm_source 1 6 lit 2
asm_check
grep -Eq '^mrustc-asm-emit restored=[1-9]' cache.log || { cat cache.log; exit 1; }
other_hits=$(asm_hits)
# an edit of a callee: its caller is restored and calls the new one (an entry depends on no other function's body,
# and a recursive function has one)
asm_source 2 6 lit 2
asm_check
leaf_hits=$(asm_hits)
[ "$leaf_hits" = "$other_hits" ] || { echo "an edited callee changed what was restored ($leaf_hits, $other_hits)"; exit 1; }
# a literal (a static too), then a static's initializer: no function's text has a static's contents, so every other function is restored
# (table with them: it reads the new TABLE), and the static that changed is not
asm_source 2 6 LIT 2
asm_check
[ "$(asm_hits)" -gt "$other_hits" ] || { echo "a literal changed and its reader was lowered"; cat cache.log; exit 1; }
asm_source 2 6 LIT 9
asm_check
[ "$(asm_hits)" -gt "$other_hits" ] || { echo "a static changed and its reader was lowered"; cat cache.log; exit 1; }
grep -Eq '^mrustc-asm-emit restored=[1-9][0-9]* stored=1 ' cache.log || { cat cache.log; exit 1; }
asm_source 3 6 LIT 9
asm_check
grep -Eq '^mrustc-asm-emit restored=[1-9][0-9]* stored=[0-9]+ statics=[1-9]' cache.log || { cat cache.log; exit 1; }
# (the statics and the allocator shims have entries too: the SSA step sees the edited function alone)
grep -q '^mrustc-ssa hits=0 misses=1$' cache.log || { cat cache.log; exit 1; }
# a static that a rewrite reads: the loop over a `dyn FnMut` is specialized with the method that the closure's vtable
# names, so a closure that changes, or another one, is lowered again with the function that has the loop
for closure in 'x + 3' 'x * 5' 'x ^ k' 'x + 4'; do
  cat >main.rs <<EOF
use std::hint::black_box;
#[inline(never)] fn each(f: &mut dyn FnMut(u32) -> u32, n: u32) -> u32 { let mut s = 0u32; for i in 0..n { s = s.wrapping_mul(7).wrapping_add(f(i)); } s }
static NAMES: [&str; 2] = ["$closure", "b"];
fn main() { let k = black_box(9u32); let mut f = |x: u32| $closure | (k & 0); println!("{} {}", each(&mut f, black_box(6)), NAMES[black_box(0)]); }
EOF
  asm_check
done
# What an edit adds or changes is in the keys of the functions that can reach it alone (MonomirScope): the others, `kept` and
# its loop among them, are restored; and a function whose own text is the same is lowered again where a type, a callee's
# signature or a static's type that it uses is another.
scope_source() {   # FIELD EXTRA-ITEMS EXTRA-STATEMENTS STATIC-TYPE CALLEE-TYPE
  cat >main.rs <<EOF
use std::hint::black_box;
struct Pair { $1, b: u16 }
static TABLE: [$4; 4] = [1, 2, 3, 4];
#[inline(never)] fn kept(n: u32) -> u32 { if n < 2 { n } else { kept(n - 1).wrapping_mul(3) ^ kept(n - 2) } }
#[inline(never)] fn sum(p: &Pair, n: u32) -> u32 { if n == 0 { p.a as u32 + p.b as u32 } else { sum(p, n - 1) + 1 } }
#[inline(never)] fn look(i: usize) -> u64 { if i > 3 { look(i - 4) } else { TABLE[i] as u64 } }
#[inline(never)] fn callee(x: $5) -> $5 { if x > 100 { callee(x - 100) } else { x + 1 } }
#[inline(never)] fn caller(n: u32) -> u64 { if n > 50 { caller(n - 50) } else { callee(n as _) as u64 } }
$2
fn main() {
  let p = Pair { a: black_box(7), b: 9 };
  println!("{} {} {} {}", kept(black_box(9)), sum(&p, 3), look(black_box(6)), caller(black_box(77)));
  $3
}
EOF
}
scope_edit() {   # LEAST-HITS, then scope_source's
  least=$1; shift
  scope_source "$@"
  asm_check
  [ "$(asm_hits)" -ge "$least" ] || { echo "only $(asm_hits) restored: $*"; cat cache.log; exit 1; }
}
scope_edit 0 'a: u32' '' '' u32 u32
scope_edit 5 'a: u32' '#[inline(never)] fn more(n: u32) -> u32 { if n > 9 { more(n / 2) } else { n } }' 'println!("{}", more(black_box(70)));' u32 u32
scope_edit 5 'a: u32' 'struct New { x: u8, y: u64 } #[inline(never)] fn new(n: u64) -> New { if n > 9 { new(n / 2) } else { New { x: 1, y: n } } }' \
  'let n = new(black_box(70)); println!("{} {}", n.x, n.y);' u32 u32
scope_edit 5 'a: u32' '' 'let mut v: Vec<[u8; 5]> = Vec::new(); v.push(black_box([1; 5])); println!("{}", v.len());' u32 u32
scope_edit 4 'a: u64' '' '' u32 u32
scope_edit 4 'a: u32' '' '' u8 u32
scope_edit 4 'a: u32' '' '' u32 u8
scope_edit 4 'a: u32' '' '' u32 u64
# off: nothing is restored or stored
asm_source 4 6 LIT 9
NFCXX_NO_ASM_CACHE=1 asm_check
! grep -q '^mrustc-asm' cache.log || { cat cache.log; exit 1; }
# a damaged entry is not used
for entry in objects/mrustc/asm/*/*; do
  case $entry in */ok) ;; *) printf x >>"$entry" ;; esac
done
asm_source 5 6 LIT 9
asm_check
[ "$(asm_hits)" = 0 ] || { echo "damaged entries were restored"; cat cache.log; exit 1; }
# the compiled helper has no hooks: with it nothing is restored
asm_source 6 6 LIT 9
"$driver" main.rs -o reference
: >cache.log
if NFCXX_PATHB_SSA_BUILD_BACKEND=mrbbc "$driver" --cache=objects --cache-log=cache.log main.rs -o program 2>/dev/null; then
  [[ $(./program) == "$(./reference)" ]]
  ! grep -q '^mrustc-asm-emit' cache.log || { cat cache.log; exit 1; }
fi
# The first edit after a first build restores too, whichever helper built the SSA: the compiled one has no hooks, so
# the driver stores the entries from its assembly (scripts/pathb-asm-store.rb) while the build links.
asm_source 1 5 lit 2
"$driver" --cache=fresh main.rs -o program
for _ in $(seq 100); do
  ls fresh/mrustc/asm/*/ok >/dev/null 2>&1 && break
  sleep 0.1
done
asm_source 1 6 lit 2
"$driver" main.rs -o reference
: >cache.log
"$driver" --cache=fresh --cache-log=cache.log main.rs -o program
[[ $(./program) == "$(./reference)" ]]
grep -Eq '^mrustc-asm-emit restored=[1-9]' cache.log || { cat cache.log; exit 1; }
# one helper process serves a build's cache requests; a process per request gives the same keys
NFCXX_CACHE_ONESHOT=1 "$driver" --cache=fresh --cache-log=cache.log main.rs -o program
grep -q '^mrustc hit ' cache.log || { cat cache.log; exit 1; }
# A build that goes through the Ruby stages runs both in one worker of its own, started before the frontend; with
# NFCXX_BACKEND_WORKER=0 they are two processes, and the caches are the same ones either way.
cat >main.rs <<EOF
#[inline(never)] fn kept(x: i32) -> i32 { x * 3 }
#[inline(never)] fn edited(x: i32) -> i32 { x + 1 }
fn main() { println!("{}", edited(kept(5))); }
EOF
rm -rf worker
NFCXX_PATHB_SSA_BUILD_BACKEND=ruby "$driver" --cache=worker main.rs -o program
[[ $(./program) == 16 ]]
sed -i.bak 's/x + 1/x + 2/' main.rs
: >cache.log
"$driver" --cache=worker --cache-log=cache.log main.rs -o program
[[ $(./program) == 17 ]]
grep -q '^mrustc-backend ' cache.log || { cat cache.log; exit 1; }
grep -Eq '^mrustc-asm-emit restored=[1-9]' cache.log || { cat cache.log; exit 1; }
sed -i.bak 's/x + 2/x + 3/' main.rs
: >cache.log
NFCXX_BACKEND_WORKER=0 "$driver" --cache=worker --cache-log=cache.log main.rs -o program
[[ $(./program) == 18 ]]
! grep -q '^mrustc-backend ' cache.log || { cat cache.log; exit 1; }
grep -Eq '^mrustc-asm-emit restored=[1-9]' cache.log || { cat cache.log; exit 1; }
# (The linker makes these programs: one that was patched has another layout, run-relink.sh.)
export NFCXX_RELINK=0
# A first build, and one with no cache directory, start the translator before the frontend (scripts/monomir-preload.rb);
# NFCXX_BACKEND_WORKER=0 starts it after. The program is the same, a failing build ends and leaves no process, and a
# build whose translator process is gone starts the plain one.
"$driver" main.rs -o early
NFCXX_BACKEND_WORKER=0 "$driver" main.rs -o late
cmp early late
rm -rf preload
"$driver" --cache=preload main.rs -o early
cmp early late
mkdir -p bin
cat >bin/ruby <<EOF
#!/bin/sh
case "\$*" in *monomir-preload.rb*) echo started >>"$PWD/preload.log"; exit 1 ;; esac
exec "$(command -v ruby)" "\$@"
EOF
chmod +x bin/ruby
rm -f early
PATH=$PWD/bin:$PATH NFCXX_PATHB_SSA_BUILD_BACKEND=ruby "$driver" main.rs -o early   # (Ruby's translator, not the compiled one)
grep -q started preload.log
cmp early late
echo 'fn main() { let x: u32 = "a"; }' >bad.rs
! timeout 60 "$driver" bad.rs -o bad >/dev/null 2>&1 || { echo "a program with an error was built"; exit 1; }
# A build with no cache directory uses the translator built with mrbbc (scripts/setup-mrbbc-scripts.rb) where it and the SSA
# step are there and fresh: no Ruby translates, the program is Ruby's translator's, and when that translator refuses or
# is damaged Ruby translates after all.
. "$root/scripts/nfcxx-mrbbc-fresh.sh"
helpers=$root/build/mrbbc-scripts
if nfcxx_mrbbc_fresh "$root" "$helpers/monomir-to-pathb" && nfcxx_mrbbc_fresh "$root" "$helpers/pathb-ssa-build"; then
  cat >bin/ruby <<EOF
#!/bin/sh
case "\$*" in *monomir-preload.rb*|*monomir-to-pathb.rb*) echo translated >>"$PWD/ruby.log" ;; esac
exec "$(command -v ruby)" "\$@"
EOF
  : >ruby.log
  PATH=$PWD/bin:$PATH "$driver" main.rs -o compiled
  [ ! -s ruby.log ] || { echo "Ruby translated where the compiled translator could"; exit 1; }
  cmp compiled late
  PATH=$PWD/bin:$PATH NFCXX_PATHB_SSA_BUILD_BACKEND=ruby "$driver" main.rs -o by-ruby
  [ -s ruby.log ] || { echo "the compiled translator ran where Ruby was asked for"; exit 1; }
  : >ruby.log
  # (a translator that writes half a module and fails)
  cat >bin/env <<EOF
#!/bin/sh
case "\$*" in *mrbbc-scripts/monomir-to-pathb*)
  for last; do :; done
  echo half >"\$last"; echo half >"\$last.part0"; echo half >"\$last.part1"; echo refused >&2; exit 1 ;;
esac
exec "$(command -v env)" "\$@"
EOF
  chmod +x bin/env
  PATH=$PWD/bin:$PATH "$driver" main.rs -o fallback 2>fallback.err
  [ -s ruby.log ] || { echo "Ruby did not translate after the compiled translator failed"; exit 1; }
  ! grep -q refused fallback.err || { cat fallback.err; exit 1; }
  cmp fallback late
  # (the first build with a cache directory too: what each translator leaves there is the same, entry by entry, and what
  # one left the other finds)
  : >ruby.log
  PATH=$PWD/bin:$PATH "$driver" --cache=by-ruby.cache main.rs -o cached-ruby 2>/dev/null
  [ -s ruby.log ] || { echo "Ruby did not translate after the compiled translator failed, with a cache"; exit 1; }
  rm bin/env
  : >ruby.log
  : >cache.log
  PATH=$PWD/bin:$PATH "$driver" --cache=by-helper.cache --cache-log=cache.log main.rs -o cached-helper
  [ ! -s ruby.log ] || { echo "Ruby translated a first build with a cache"; exit 1; }
  grep -Eq '^mrustc-lowered hits=0 misses=[1-9]' cache.log || { cat cache.log; exit 1; }
  grep -Eq '^mrustc-asm hits=0 misses=[1-9]' cache.log || { cat cache.log; exit 1; }
  cmp cached-ruby cached-helper
  for cache in by-ruby by-helper; do
    for _ in $(seq 200); do ls $cache.cache/mrustc/asm/*/ok >/dev/null 2>&1 && break; sleep 0.1; done
  done
  diff -r by-ruby.cache/mrustc/lowered by-helper.cache/mrustc/lowered
  diff -r by-ruby.cache/mrustc/asm by-helper.cache/mrustc/asm
  [ -n "$(find by-helper.cache/mrustc/lowered -type f)" ]
fi
# With a cache directory nothing has filled the frontend runs beside the lookup: the same program, for one with a module
# (whose key needs the dump) as well, the same cache for the next build, and an error is still an error.
mkdir -p mods
echo 'pub fn value() -> i32 { 31 }' >mods/part.rs
echo 'mod part; fn main() { println!("{}", part::value()); }' >mods/main.rs
for round in miss hit; do
  : >cache.log
  "$driver" --cache=beside --cache-log=cache.log mods/main.rs -o modular
  [[ $(./modular) == 31 ]]
  grep -q "^mrustc $round " cache.log || { cat cache.log; exit 1; }
done
! timeout 60 "$driver" --cache=broken bad.rs -o bad >bad.log 2>&1 || { echo "a program with an error was built"; exit 1; }
grep -q 'mrustc failed' bad.log
# The background run that fills the function caches starts after the link and removes the build's directory when it ends.
mkdir -p tmps
TMPDIR=$PWD/tmps "$driver" --cache=filled main.rs -o program
for _ in $(seq 200); do [ -n "$(ls tmps)" ] || break; sleep 0.1; done
[ -z "$(ls tmps)" ] || { echo "left behind: $(ls tmps)"; exit 1; }
sed -i.bak 's/x + 3/x + 4/' main.rs
: >cache.log
"$driver" --cache=filled --cache-log=cache.log main.rs -o program
[[ $(./program) == 19 ]]
grep -Eq '^mrustc-asm-emit restored=[1-9]' cache.log || { cat cache.log; exit 1; }
# A source that is newer than the program starts the frontend beside the lookup. When the lookup hits after all, a file that
# was only touched or an edit taken back, the program is the cache's and nothing that was started is left.
cp main.rs kept.rs
for change in none touch edit back; do
  case $change in
    touch) touch main.rs ;;
    edit) sed -i.bak 's/x + 4/x + 5/' main.rs ;;
    back) cp kept.rs main.rs ;;
  esac
  : >cache.log
  TMPDIR=$PWD/tmps "$driver" --cache=filled --cache-log=cache.log main.rs -o program
  if [ $change = edit ]; then
    grep -q '^mrustc miss ' cache.log
    [[ $(./program) == 20 ]]
  else
    grep -q '^mrustc hit ' cache.log || { cat cache.log; exit 1; }
    [[ $(./program) == 19 ]]
  fi
done
for _ in $(seq 100); do [ -n "$(ls tmps)" ] || break; sleep 0.1; done
[ -z "$(ls tmps)" ] || { echo "left behind: $(ls tmps)"; exit 1; }
# An edit's worker starts with what the last build of the source knew of its dump, left in the cache once that build had
# ended. MONOMIR_MEMO_CHECK=1 computes each such value plainly as well and stops the build if the two differ. A state that is
# damaged, or another translator's, is not used, and the program is the same with it, without it and with none kept.
mkdir -p learn
memo_settled() {
  for _ in $(seq 200); do
    [ -z "$(ls learned/mrustc/memo 2>/dev/null | grep -v -- '_-O$')" ] && [ -n "$(ls learned/mrustc/memo 2>/dev/null)" ] &&
      [ "$(stat -c %i learned/mrustc/memo/*_-O 2>/dev/null || stat -f %i learned/mrustc/memo/*_-O)" != "${1:-}" ] && return 0
    sleep 0.1
  done
  echo "no state was left: $(ls learned/mrustc/memo)"; exit 1
}
memo_inode() { stat -c %i learned/mrustc/memo/*_-O 2>/dev/null || stat -f %i learned/mrustc/memo/*_-O; }
learn_source() {
  cat >learn/main.rs <<EOF
static WORDS: [&str; 2] = ["one", "$3"];
struct Pair { a: i32, b: $2 }
#[inline(never)] fn kept(x: i32) -> i32 { x * 3 }
#[inline(never)] fn edited(p: &Pair) -> i32 { p.a + p.b as i32 + $1 }
fn main() { println!("{} {}", edited(&Pair { a: kept(5), b: 2 }), WORDS[1]); }
EOF
}
learn_source 0 i32 two
"$driver" --cache=learned learn/main.rs -o program -O
[[ $(./program) == "17 two" ]]
memo_settled
step=0
for change in body type static damaged version; do
  step=$((step + 1))
  known=1
  case $change in
    body) learn_source $step i32 two; want="$((17 + step)) two" ;;
    type) learn_source $step i64 two; want="$((17 + step)) two" ;;
    static) learn_source $step i64 three; want="$((17 + step)) three" ;;
    damaged) learn_source $step i64 three; want="$((17 + step)) three"; known=
      ruby -e 'f = ARGV[0]; s = File.binread(f); s.setbyte(s.size / 2, s.getbyte(s.size / 2) ^ 1); File.binwrite(f, s)' learned/mrustc/memo/*_-O ;;
    version) learn_source $step i64 three; want="$((17 + step)) three"; known=
      ruby -e 'f = ARGV[0]; s = File.binread(f); s.setbyte(0, s.getbyte(0) ^ 1); File.binwrite(f, s)' learned/mrustc/memo/*_-O ;;
  esac
  inode=$(memo_inode)
  # (the same caches but for the state: a restored function has another place in the program than a compiled one)
  rm -rf twin
  cp -Rp learned twin
  : >cache.log
  MONOMIR_MEMO_CHECK=1 "$driver" --cache=learned --cache-log=cache.log learn/main.rs -o program -O
  [[ $(./program) == "$want" ]] || { echo "$change: $(./program), not $want"; exit 1; }
  grep -q '^mrustc-backend ' cache.log || { cat cache.log; exit 1; }
  if [ -n "$known" ]; then
    grep -q '^mrustc-backend .* memo$' cache.log || { echo "$change: the state was not used"; cat cache.log; exit 1; }
  else
    ! grep -q '^mrustc-backend .* memo$' cache.log || { echo "$change: the state was used"; cat cache.log; exit 1; }
  fi
  NFCXX_SESSION_MEMO=0 "$driver" --cache=twin learn/main.rs -o without -O
  cmp program without || { echo "$change: the program is not the one built without the state"; exit 1; }
  memo_settled "$inode"
done
inode=$(memo_inode)
learn_source 9 i64 three
: >cache.log
NFCXX_SESSION_MEMO=0 "$driver" --cache=learned --cache-log=cache.log learn/main.rs -o program -O
[[ $(./program) == "26 three" && $(memo_inode) == "$inode" ]]
! grep -q '^mrustc-backend .* memo$' cache.log || { cat cache.log; exit 1; }

# ---- the assembler that reads the restored functions while the edited one is converted ----
# Its object has the symbols of the file's, with their sizes; where it fails the driver assembles the file.
symbols() { nm -S "$1" | awk 'NF == 4 { print $2, $3, $4 }' | sort; }
learn_source 1 i32 two
"$driver" --cache=streamed learn/main.rs -o program -O
memo_settled_in() { for _ in $(seq 200); do [ -z "$(ls "$1"/mrustc/memo/*_-O 2>/dev/null)" ] || return 0; sleep 0.1; done; exit 1; }
memo_settled_in streamed
rm -rf whole; cp -Rp streamed whole
learn_source 2 i32 two
: >cache.log
"$driver" --cache=streamed --cache-log=cache.log learn/main.rs -o program -O
grep -q '^mrustc-as streamed$' cache.log || { cat cache.log; exit 1; }
: >cache.log
NFCXX_AS_STREAM=0 "$driver" --cache=whole --cache-log=cache.log learn/main.rs -o without -O
! grep -q '^mrustc-as ' cache.log || { cat cache.log; exit 1; }
[[ $(./program) == "19 two" && $(./without) == "19 two" ]]
cmp <(symbols program) <(symbols without)
mkdir -p no-stream
cat >no-stream/as <<EOF
#!/bin/sh
for last; do :; done
[ "\$last" != - ] || { cat >/dev/null; exit 1; }
exec $(command -v as) "\$@"
EOF
chmod +x no-stream/as
PATH=$PWD/no-stream:$PATH "$driver" --cache=refusing learn/main.rs -o program -O
memo_settled_in refusing
learn_source 3 i32 two
: >cache.log
PATH=$PWD/no-stream:$PATH "$driver" --cache=refusing --cache-log=cache.log learn/main.rs -o program -O
grep -q '^mrustc-as failed$' cache.log || { cat cache.log; exit 1; }
[[ $(./program) == "20 two" ]]

# ---- the linked program's entry: copied after the build ----
linked() { find "$1/mrustc/linked" -type f ! -name '.*' 2>/dev/null | wc -l; }
linked_settled() {   # linked_settled CACHE COUNT
  for _ in $(seq 200); do [ "$(linked "$1")" != "$2" ] || return 0; sleep 0.02; done
  echo "$(linked "$1") linked programs in $1, not $2"; exit 1
}
echo 'fn main() { println!("copied"); }' >main.rs
"$driver" --cache=copies main.rs -o program -O
linked_settled copies 1
cmp program copies/mrustc/linked/*
[ -x "$(echo copies/mrustc/linked/*)" ]
rm program
"$driver" --cache=copies main.rs -o program -O
[[ $(./program) == copied && $(linked copies) == 1 ]]
[ -z "$(find copies/mrustc/linked -name '.link-*')" ] || { echo "a staged copy is left"; exit 1; }
# A program that is large enough to be changed while it is copied: one that is written to is not stored, one whose name is
# taken by another file is stored as it was. The answer does not wait for the copy, and neither does a reader of its errors.
cat >copy.rb <<'EOF'
require "digest"
require "fileutils"
root, how, tries = ARGV
Dir.mkdir("tmp-#{how}")
File.write("tmp-#{how}/crates", "#{File.expand_path("main.rs")}\n")
program = File.expand_path("large-#{how}")
File.binwrite(program, "program " * (16 << 20))
before = Digest::SHA256.file(program).hexdigest
errors, errors_end = IO.pipe
helper = IO.popen(["ruby", "--disable-gems", "#{root}/scripts/mrustc-cache.rb", "--session", err: errors_end], "r+b")
errors_end.close
args = ["link-store", File.expand_path("large-cache-#{how}"), File.expand_path("tmp-#{how}"), "a-key"]
helper.write([args.size, "", "", "", program, "mold", "/bin/sh", *args].map { |s| "#{s}\0" }.join)
helper.flush
abort "no answer" unless helper.gets == "\n"
case how
when "written" then File.open(program, "r+b") { |f| f.write("another ") }
when "replaced"
  File.binwrite("#{program}.new", "new")
  File.rename("#{program}.new", program)
end
helper.close_write
abort "errors: #{errors.read}" unless errors.read.empty?
early = Dir["large-cache-#{how}/mrustc/linked/*"].empty?
helper.close
entries = Dir["large-cache-#{how}/mrustc/linked/*"]
left = Dir.children("large-cache-#{how}/mrustc/linked").size - entries.size
abort "#{how}: a staged copy is left" unless left.zero?
unless early
  # (the copy can be over before a busy machine lets this process look; one that waits is late each time)
  abort "#{how}: the errors' reader waited for the copy" if tries.to_i == 5
  FileUtils.rm_rf(["tmp-#{how}", "large-cache-#{how}", program])
  exec("ruby", __FILE__, root, how, (tries.to_i + 1).to_s)
end
if how == "written" then abort "stored a program that was written to" unless entries.empty?
else abort "#{how}: not the program that was linked" unless entries.map { |f| Digest::SHA256.file(f).hexdigest } == [before]
end
EOF
for how in kept written replaced; do ruby copy.rb "$root" $how; done
rm -rf large-*
echo "mrustc cache checks passed"
