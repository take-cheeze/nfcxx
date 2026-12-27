#!/usr/bin/env bash
# The link of an edit without a linker (scripts/mrustc-relink.rb): each fixture, as successive edits of one file, behaves as the
# program that the linker makes; and whatever the hole has no place for is left to the linker, with its result and its message.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
driver=$root/scripts/mrustc-monomir.sh
unset NFCXX_CACHE NFCXX_CACHE_LOG MRUSTC_NFCC_KEEP MRUSTC_MONOMIR_OWN NFCXX_RELINK NFCXX_LD
export NFCXX_ASM_SHARED=   # (what other programs left is run-shared.sh's)
export NFCXX_RELINK_SHARED=   # (the cache directory's bases; the shared one is the last part)
if [[ $OSTYPE != linux* || $HOSTTYPE != x86_64 ]]; then echo "relink: only on x86-64 Linux"; exit 0; fi
tmp=$(mktemp -d)
pids=()
finish() {
  local status=$?
  cd /
  for pid in ${pids[@]+"${pids[@]}"}; do kill "$pid" 2>/dev/null || true; done
  wait
  for dir in "$tmp"/lane?/on "$tmp"/one/{objects,shared,new1,new3}; do for _ in $(seq 50); do [ -n "$(find "$dir/mrustc/base" -mindepth 1 -type d 2>/dev/null)" ] || break; sleep 0.1; done; done
  rm -rf "$tmp" 2>/dev/null || { sleep 2; rm -rf "$tmp"; }
  exit $status
}
trap finish EXIT
set -E; trap 'echo "FAIL: line $LINENO: $BASH_COMMAND"' ERR
fail() { echo "FAIL: $*"; exit 1; }
# The base of a cache directory is made after a build has ended: wait until nothing is at work there.
settle() {
  local _
  for _ in $(seq 300); do
    if compgen -G "$1/mrustc/base/*.lock" >/dev/null && [ -z "$(find "$1/mrustc/base" -mindepth 1 -type d)" ] &&
       [ -n "$(find "$1/mrustc/base" -type f ! -name '*.lock')" ]; then return 0; fi
    sleep 0.1
  done
  fail "no base in $1: $(ls "$1/mrustc" "$1/mrustc/base" 2>&1)"
}

# ---- the fixtures, in three lanes ----
lane() {
  trap - EXIT
  local dir=$tmp/lane$1 n=0 patched=0 name f status
  mkdir -p "$dir"
  cd "$dir"
  echo 'fn main() { println!("first"); }' >main.rs
  "$driver" --cache=on main.rs -o program -O >/dev/null 2>&1
  settle on
  for f in "$root"/tests/mrustc/*.rs; do
    n=$((n + 1))
    [ $((n % 3)) = "$1" ] || continue
    name=$(basename "$f" .rs)
    cp "$f" main.rs
    for round in 1 2; do
      : >log
      "$driver" --cache=on --cache-log=log main.rs -o program -O 2>err || fail "$name: $(tail -3 err)"
      ! grep -q '^mrustc-relink ok' log || break
      # (a library function that no program before called, or more code than there is room for: the linker's this time, and
      # in the next base, which the second round has to be written into)
      grep -Eq '^mrustc-relink (no |\.text of [0-9]+ bytes$)' log || fail "$name: $(grep relink log || echo "no request")"
      settle on
      echo "// again" >>main.rs
    done
    grep -q '^mrustc-relink ok' log || fail "$name: refused again: $(grep relink log)"
    patched=$((patched + 1))
    NFCXX_RELINK=0 "$driver" --cache=off main.rs -o linked -O 2>/dev/null
    for program in program linked; do
      status=0
      (cd "$root" && timeout 60 "$dir/$program" </dev/null >"$dir/$program.out" 2>"$dir/$program.err") || status=$?
      echo "exit $status" >>$program.out
    done
    if [ "$name" = speed ]; then sed -i 's/\( [0-9]*\)\{3\}$//' program.out linked.out; fi   # (its last columns are times)
    cmp program.out linked.out || fail "$name: another output"
    cmp program.err linked.err || fail "$name: another error output: $(cat program.err linked.err)"
    [ -z "$(readelf -aW program 2>&1 >/dev/null | head -3)" ] || fail "$name: readelf: $(readelf -aW program 2>&1 >/dev/null | head -3)"
    [ "$(nm program | grep -c 'nfcxx_hole\.0')" = 0 ] || fail "$name: names of the hole"
  done
  settle on
  [ -z "$(find . -maxdepth 1 -name '*.nfcxx-*')" ] || fail "left behind: $(ls)"
  echo "$patched" >"$tmp/patched$1"
}
for i in 0 1 2; do lane $i & pids+=($!); done

# ---- one program's edits ----
mkdir "$tmp/one"
cd "$tmp/one"
build() {   # build WANT-IN-LOG EXPECTED-OUTPUT [driver arguments]
  local want=$1 expected=$2 out
  shift 2
  : >log
  "$driver" --cache=objects --cache-log=log main.rs -o program -O "$@" 2>err || fail "build: $(tail -3 err)"
  grep -q "^mrustc-relink $want" log || fail "not '$want': $(grep relink log || echo "no request")"
  out=$(./program 2>/dev/null) || true
  [ "$out" = "$expected" ] || fail "'$out', not '$expected'"
}
source_of() {   # source_of NUMBER ITEMS STATEMENTS
  cat >main.rs <<EOF
struct Noisy(&'static str);
impl Drop for Noisy { fn drop(&mut self) { println!("drop {}", self.0); } }
extern "C" { fn backtrace(to: *mut *mut u8, room: i32) -> i32; }
static mut COUNT: i32 = $1;
static NAMES: [&str; 3] = ["a", "b", "c$1"];
#[inline(never)] fn deep(n: i32) -> i32 {
  let mut to = [std::ptr::null_mut(); 99];
  if n == 0 { unsafe { backtrace(to.as_mut_ptr(), 99) } } else { deep(n - 1) + to[0].is_null() as i32 - 1 }
}
$2
fn main() {
  let _x = Noisy("last");
  // (the C library walks the frames by the program's unwind records: 40 more of them, 40 more frames)
  unsafe { COUNT += 1; println!("{} {} {}", deep(45) - deep(5), COUNT, NAMES[2]); }
  let t = std::thread::spawn(|| { let v: Vec<u64> = (0..1000).collect(); v.iter().sum::<u64>() });
  println!("{}", t.join().unwrap());
  $3
}
EOF
}
says() { printf '40 %d c%d\n499500%s\ndrop last' $(($1 + 1)) "$1" "${2:+
$2}"; }
source_of 1 "" ""
"$driver" --cache=objects main.rs -o program -O
expected=$(./program 2>/dev/null) || fail "the first program"
[ "$expected" = "$(says 1)" ] || fail "the first program: $expected"
settle objects
source_of 2 "" ""
build ok "$(says 2)"
# (a debugger, a profiler and a backtrace find the program's functions by name, and the mode is an executable's)
[ "$(nm program | grep -c ' t .*4deep')" = 1 ] || fail "no name of deep: $(nm program | grep -c .)"
[ -x program ]
[ "$(readelf -n program | grep -c 'Build ID')" = 1 ]
id=$(readelf -n program | sed -n 's/.*Build ID: //p')
source_of 3 "" ""
build ok "$(says 3)"
[ "$(readelf -n program | sed -n 's/.*Build ID: //p')" != "$id" ] || fail "two programs with one build ID"
# The linker's: a function of the C library that the base does not import; its base for the next edit has it.
getters='extern "C" { fn labs(x: i64) -> i64; }'
source_of 4 "$getters" 'unsafe { println!("{}", labs(-7) == 7); }'
build "no labs" "$(says 4 true)"
settle objects
source_of 5 "$getters" 'unsafe { println!("{}", labs(-7) == 7); }'
build ok "$(says 5 true)"
# (a global name of its own)
source_of 7 '#[no_mangle] pub extern "C" fn relink_own_name(x: i32) -> i32 { x + 7 }' 'println!("{}", relink_own_name(1));'
build ok "$(says 7 8)"
# More than the hole has room for: the linker's once, and in the next base.
many=$(for i in $(seq 700); do echo "#[inline(never)] #[no_mangle] pub fn many_$i(x: u64) -> u64 { let mut s = x; for i in 0..(x + $i) { s = s.wrapping_mul(i ^ $i).rotate_left(3) + $i; } s }"; done)
calls="let mut s = 0u64; $(for i in $(seq 700); do echo -n "s ^= many_$i(3);"; done) println!(\"{}\", s != 1);"
source_of 8 "$many" "$calls"
build '[0-9]* functions\|\.[a-z_]* of [0-9]* bytes' "$(says 8 true)"
settle objects
source_of 9 "$many" "$calls"
build ok "$(says 9 true)"
# What an object of the route does not have today: a program's object with one thing more, each left to the linker.
mkdir bin
cat >bin/cc <<EOF
#!/bin/sh
for a in "\$@"; do case \$a in */prog.o) cp "\$a" "$PWD/prog.o"; cp "\$(dirname "\$a")/crates" "$PWD/crates" ;; esac; done
exec $(command -v cc) "\$@"
EOF
chmod +x bin/cc
PATH=$PWD/bin:$PATH NFCXX_RELINK=0 "$driver" main.rs -o program -O
crate_name=$(nm "$(head -1 crates)" | awk '$2 == "T" && !name { name = $3 } END { print name }')
libs=(-lutil -lrt -lpthread -lm -ldl -lc -lgcc_s -latomic)
ruby "$root/scripts/mrustc-relink.rb" unit "" prog.o crates "${libs[@]}"
refusal() {   # refusal WANT ASSEMBLY [STACK-NOTE]
  printf '%b\n%s\n' "$2" "${3-.section .note.GNU-stack,\"\",@progbits}" >more.s
  as more.s -o more.o
  ld -r prog.o more.o -o both.o
  ruby -r"$root/scripts/mrustc-relink.rb" -e '
    link = MrustcRelink.new("unit", "", "both.o", File.expand_path("unit-program"), "crates", ARGV)
    puts link.link' -- "${libs[@]}" >answer
  grep -q "^$1" answer || fail "not '$1' for '$2': $(cat answer)"
}
refusal true '.text\n.globl _ZN4more\n_ZN4more: ret'
[ "$(./unit-program 2>/dev/null)" = "$(./program 2>/dev/null)" ] || fail "the unit's program"
rm unit-program
# A session's worker that has time to fork the next build's child after a link was announced: the child does not keep the
# program open for writing, with which it could not be started ("Text file busy").
ruby -rtimeout - "$root" "$PWD" "${libs[@]}" <<'EOF' || fail "a program that the worker's child has open"
root, dir, *libs = ARGV
io = IO.popen({ "NFCXX_SESSION_MEMO" => nil }, ["ruby", "--disable-gems", "#{root}/scripts/mrustc-backend-session.rb"], "r+", err: File::NULL)
send = ->(*fields) { io.write([fields.size, *fields].map { |f| "#{f}\0" }.join); io.flush }
out = "#{dir}/held-program"
send.("relink-ready", "#{dir}/unit", "", "#{dir}/prog.o", out, "#{dir}/crates", *libs)
sleep 0.05 until Dir.glob("#{out}.nfcxx-*").any?
File.write("#{dir}/held.mir", "")
send.("learn", "#{dir}/held.mir", "")
send.("relink", "")
answer = Timeout.timeout(60) { io.gets }
begin
  system(out, out: File::NULL, err: File::NULL, exception: true)
  started = true
rescue SystemCallError => e
  warn e.message
  started = false
end
io.close
exit(answer == "0\n" && started)
EOF
rm held-program
refusal "a library's name getenv" '.text\n.globl getenv\ngetenv: ret'
refusal "a library's name malloc" '.text\n.weak malloc\nmalloc: ret'
refusal "a second definition of $crate_name" ".text\\n.globl \"$crate_name\"\\n\"$crate_name\": ret"
refusal "no relink_missing" '.text\ncall relink_missing'
refusal "a section .init_array" '.section .init_array,"aw"\n.quad 0'
refusal "a section .text.apart" '.section .text.apart,"ax"\nret'
refusal "a relocation of type" '.text\nmovq getenv@GOTPCREL(%rip), %rax'
refusal "a thread local" '.text\nmovq %fs:mine@tpoff, %rax\n.section .tbss,"awT",@nobits\nmine: .quad 0'
refusal "an address in .text" '.text\n.quad main'
refusal "a section aligned to 4096" '.text\n.balign 4096\nret'
refusal "an executable stack" '.text\nret' '.section .note.GNU-stack,"x",@progbits'
[ ! -e unit-program ] || fail "a program after a refusal"
# A name that nothing defines is the linker's error, and no program is left that looks like a result.
source_of 10 'extern "C" { fn relink_missing() -> i32; }' 'unsafe { println!("{}", relink_missing()); }'
! "$driver" --cache=objects main.rs -o missing -O 2>err || fail "a program with an undefined name was linked"
grep -q relink_missing err || fail "no message: $(cat err)"
[ ! -e missing ] || fail "a program was left"
settle objects
# A base that is damaged, or was made of files that are not these, is not used but made again.
base=$(find objects/mrustc/base -type f ! -name '*.lock' -size +1000k)
ruby -e 'f = ARGV[0]; s = File.binread(f); s.setbyte(s.size - 40, s.getbyte(s.size - 40) ^ 1); File.binwrite(f, s)' "$base"
source_of 11 "" ""
build "a damaged base" "$(says 11)"
sleep 0.2; settle objects
source_of 12 "" ""
build ok "$(says 12)"
ruby -rzlib -e '
  f = ARGV[0]; s = File.binread(f); n, = s.byteslice(-16, 16).unpack("Q<Q<")
  index = Marshal.load(s.byteslice(-16 - n, n)); index[:inputs][0][2] += 1
  body = Marshal.dump(index)
  File.binwrite(f, s.byteslice(0, s.bytesize - 16 - n) + body + [body.bytesize, Zlib.crc32(body)].pack("Q<Q<"))' "$base"
source_of 13 "" ""
build "a base of other files" "$(says 13)"
sleep 0.2; settle objects
source_of 14 "" ""
build ok "$(says 14)"
# An output that is a link stays one; the switch turns it all off.
source_of 15 "" ""
ln -sf elsewhere through
: >log
"$driver" --cache=objects --cache-log=log main.rs -o through -O
grep -q '^mrustc-relink an output that is not a file' log || fail "$(cat log)"
source_of 16 "" ""
: >log
NFCXX_RELINK=0 "$driver" --cache=objects --cache-log=log main.rs -o program -O
! grep -q '^mrustc-relink' log || fail "the switch"
[ "$(./program 2>/dev/null)" = "$(says 16)" ]
[ -z "$(find . -maxdepth 1 -name '*.nfcxx-*')" ] || fail "left behind: $(ls)"
# In a session the worker does it as well.
settle objects
source_of 17 "" ""
coproc SESSION { NFCXX_CACHE=$PWD/objects NFCXX_CACHE_LOG=$PWD/session.log exec "$root/scripts/mrustc-session.rb" main.rs -o program -O 2>err; }
session=$SESSION_PID
for i in 17 18 19; do
  source_of $i "" ""
  echo build >&"${SESSION[1]}"
  read -r answer <&"${SESSION[0]}"
  [ "$answer" = ok ] || fail "session: $answer $(cat err)"
  [ "$(./program 2>/dev/null)" = "$(says $i)" ] || fail "session: $(./program 2>/dev/null)"
done
[ "$(grep -c '^mrustc-relink ok' session.log)" -ge 2 ] || fail "session: $(grep relink session.log)"
eval "exec ${SESSION[1]}>&-"
wait "$session"
# The base of all cache directories, and of builds without one: the first build in it makes it, and what that program was does
# not matter. A first build is then linked without the linker, in and out of a session.
export NFCXX_RELINK_SHARED=$PWD/shared/mrustc/base
source_of 20 'static mut LARGE: [u8; 200_000] = [0; 200_000];' 'unsafe { LARGE[COUNT as usize] = 1; println!("{}", LARGE[21] == 1); }'   # (one that has no room in it)
: >log
"$driver" --cache-log=log main.rs -o program -O
grep -q '^mrustc-relink no base$' log || fail "the first of all: $(cat log)"
settle shared
base=$(find shared/mrustc/base -type f ! -name '*.lock')
first() {   # first WANT-IN-LOG EXPECTED [driver arguments]: with no cache directory or a new one
  : >log
  "$driver" --cache-log=log main.rs -o program -O "${@:3}" 2>err || fail "first: $(tail -3 err)"
  grep -q "^mrustc-relink $1" log || fail "first: not '$1': $(grep relink log || echo "no request")"
  [ "$(./program 2>/dev/null)" = "$2" ] || fail "first: another output"
}
first '\.[a-z]* of [0-9]* bytes' "$(says 20 true)"
sleep 0.5
[ "$(find shared/mrustc/base -type f ! -name '*.lock')" = "$base" ] && [ ! -e for-* ] || fail "the shared base was made for a program"
source_of 21 "" ""
first ok "$(says 21)"
first ok "$(says 21)" --cache=new1
[ ! -e new1/mrustc/base ] || fail "a base of its own for nothing"
source_of 22 "" ""
first ok "$(says 22)" --cache=new1
# (what it refuses is in the cache directory's own, which comes first then)
source_of 23 "$getters" 'unsafe { println!("{}", labs(-7) == 7); }'
first "no labs" "$(says 23 true)" --cache=new1
settle new1
source_of 24 "$getters" 'unsafe { println!("{}", labs(-7) == 7); }'
first ok "$(says 24 true)" --cache=new1
rm -rf new2
coproc SESSION { NFCXX_CACHE=$PWD/new2 NFCXX_CACHE_LOG=$PWD/session2.log exec "$root/scripts/mrustc-session.rb" main.rs -o program -O 2>err; }
session=$SESSION_PID
for i in 25 26; do   # (the edit follows at once)
  source_of $i "" ""
  echo build >&"${SESSION[1]}"
  read -r answer <&"${SESSION[0]}"
  [ "$answer" = ok ] || fail "session: $answer $(cat err)"
done
[ "$(./program 2>/dev/null)" = "$(says 26)" ] || fail "session: another output"
[ "$(grep -c '^mrustc-relink ok' session2.log)" = 2 ] || fail "session: $(grep relink session2.log)"
grep -q '^mrustc-asm hits=[1-9]' session2.log || fail "the edit that followed at once found no entries: $(grep asm session2.log)"
eval "exec ${SESSION[1]}>&-"
wait "$session"
# A library that this user cannot write to, or a directory that cannot be made: the cache directory has it as before.
: >file
NFCXX_RELINK_SHARED=$PWD/file/base first "no base" "$(says 26)" --cache=new3
settle new3
source_of 27 "" ""
NFCXX_RELINK_SHARED=$PWD/file/base first ok "$(says 27)" --cache=new3
# (the bases of tools and scripts that have changed since are removed: eight stay)
for i in $(seq 10 21); do touch -d 2020-01-01 "shared/mrustc/base/$(printf "%064d" "$i")"; done
rm "$base"
NFCXX_RELINK_SHARED=$PWD/shared/mrustc/base first "no base" "$(says 27)"
settle shared
sleep 0.3
[ -s "$base" ] || fail "the base was not made again"
[ "$(find shared/mrustc/base -type f ! -name '*.lock' | wc -l)" = 8 ] || fail "$(ls shared/mrustc/base)"
for pid in "${pids[@]}"; do wait "$pid" || fail "a lane of the fixtures"; done
echo "relink: $(($(cat "$tmp/patched0") + $(cat "$tmp/patched1") + $(cat "$tmp/patched2"))) fixtures patched, each as linked; fallbacks, session and shared base ok"
